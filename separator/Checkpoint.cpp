#include "Checkpoint.h"

#include "PlatformFile.h"
#include "Sha256.h"

#include <algorithm>
#include <array>
#include <bit>
#include <optional>
#include <span>
#include <utility>

// Everything here works on the bytes that were hashed, and nothing trusts a number from the file: sizes are compared
// with what is left before they are used, in 64 bits, where the sum of two 32-bit ones cannot overflow.
namespace deejai::separator
{
namespace
{
using Bytes = std::span<const std::uint8_t>;

[[noreturn]] void refuse(CheckpointProblem problem, const char *message)
{
    throw CheckpointError(problem, message);
}

[[noreturn]] void damaged(const char *message)
{
    refuse(CheckpointProblem::Damaged, message);
}

std::string_view asText(Bytes bytes)
{
    return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
}

// Reads forward and never past the end.
class Cursor
{
  public:
    explicit Cursor(Bytes bytes) : left_(bytes)
    {
    }

    Bytes take(std::uint64_t size)
    {
        if (size > left_.size())
            damaged("The checkpoint ends too soon");
        const auto taken = left_.first(static_cast<std::size_t>(size));
        left_ = left_.subspan(taken.size());
        return taken;
    }

    // Little endian, up to four bytes.
    std::uint32_t number(int size)
    {
        return static_cast<std::uint32_t>(wideNumber(size));
    }

    // Little endian, up to eight bytes.
    std::uint64_t wideNumber(int size = 8)
    {
        std::uint64_t value = 0;
        int shift = 0;
        for (const auto byte : take(static_cast<std::uint64_t>(size)))
        {
            value |= std::uint64_t{byte} << shift;
            shift += 8;
        }
        return value;
    }

    std::string_view line()
    {
        const auto end = std::ranges::find(left_, std::uint8_t{'\n'});
        const auto text = asText(take(static_cast<std::uint64_t>(end - left_.begin())));
        take(1);
        return text;
    }

    void expect(std::string_view signature)
    {
        if (asText(take(signature.size())) != signature)
            damaged("The checkpoint is not the ZIP that it should be");
    }

    bool atEnd() const
    {
        return left_.empty();
    }

  private:
    Bytes left_;
};

Bytes slice(Bytes bytes, std::uint64_t offset, std::uint64_t size)
{
    Cursor cursor(bytes);
    cursor.take(offset);
    return cursor.take(size);
}

using Entries = std::map<std::string_view, Bytes>;

// Only what torch.save writes: one file, no compression and no comments.
Entries readZip(Bytes file)
{
    constexpr std::uint64_t kEndSize = 22;
    // The 64-bit copy of the ending, which torch.save always writes. Files this small do not need it.
    constexpr std::uint64_t kWideEndSize = 56 + 20;
    if (file.size() < kEndSize)
        damaged("The checkpoint is too short");
    const auto endOffset = file.size() - kEndSize;
    Cursor end(file.last(kEndSize));
    end.expect("PK\5\6");
    const auto disks = end.number(4);
    const auto count = end.number(2);
    const auto total = end.number(2);
    const std::uint64_t directorySize = end.number(4);
    const std::uint64_t directoryOffset = end.number(4);
    const auto comment = end.number(2);
    const auto directoryEnd = directoryOffset + directorySize;
    if (disks != 0 || count != total || comment != 0 ||
        (directoryEnd != endOffset && directoryEnd + kWideEndSize != endOffset))
        damaged("The ending of the checkpoint does not match its size");
    if (directoryEnd != endOffset)
    {
        Cursor wide(slice(file, directoryEnd, kWideEndSize));
        const auto same = [&wide](std::uint64_t expected, int size = 8) {
            if (wide.wideNumber(size) != expected)
                damaged("The two endings of the checkpoint do not match");
        };
        wide.expect("PK\6\6");
        same(56 - 12); // what is left of this record
        wide.take(4);  // versions
        same(0);       // disks
        same(count);
        same(count);
        same(directorySize);
        same(directoryOffset);
        wide.expect("PK\6\7");
        same(0, 4); // disk
        same(directoryEnd);
        same(1, 4); // disks
    }

    const auto contents = file.first(static_cast<std::size_t>(directoryOffset));
    Cursor directory(slice(file, directoryOffset, directorySize));
    Entries entries;
    for (std::uint32_t i = 0; i < count; ++i)
    {
        directory.expect("PK\1\2");
        directory.take(4); // versions
        const auto flags = directory.number(2);
        const auto method = directory.number(2);
        directory.take(8); // date and checksum, which the SHA-256 makes needless
        const auto packed = directory.number(4);
        const auto size = directory.number(4);
        const auto nameSize = directory.number(2);
        const auto extraSize = directory.number(2);
        const auto commentSize = directory.number(2);
        directory.take(8); // disk and attributes
        const auto offset = directory.number(4);
        const auto name = asText(directory.take(nameSize));
        directory.take(std::uint64_t{extraSize} + commentSize);
        if ((flags & 1U) != 0 || method != 0 || packed != size)
            damaged("The checkpoint is compressed or encrypted");

        Cursor entry(contents);
        entry.take(offset);
        entry.expect("PK\3\4");
        entry.take(22); // the same again, except that the sizes may be missing
        const auto localNameSize = entry.number(2);
        const auto localExtraSize = entry.number(2);
        if (asText(entry.take(localNameSize)) != name)
            damaged("An entry of the checkpoint has two names");
        entry.take(localExtraSize);
        if (!entries.emplace(name, entry.take(size)).second)
            damaged("Two entries of the checkpoint have the same name");
    }
    if (!directory.atEnd())
        damaged("The directory of the checkpoint has something else");
    return entries;
}

enum class Name
{
    Model,
    Fraction,
    HalfStorage,
    RebuildTensor,
    OrderedDict,
    NumpyType,
    NumpyScalar,
    Encode,
};

struct KnownName
{
    std::string_view module, name;
    Name value;
};

constexpr std::array kNames{
    KnownName{"demucs.htdemucs", "HTDemucs", Name::Model},
    KnownName{"fractions", "Fraction", Name::Fraction},
    KnownName{"torch", "HalfStorage", Name::HalfStorage},
    KnownName{"torch._utils", "_rebuild_tensor_v2", Name::RebuildTensor},
    KnownName{"collections", "OrderedDict", Name::OrderedDict},
    KnownName{"numpy", "dtype", Name::NumpyType},
    KnownName{"numpy.core.multiarray", "scalar", Name::NumpyScalar},
    KnownName{"_codecs", "encode", Name::Encode},
};

// The 29 opcodes of the official file. There is no other.
enum Opcode : std::uint8_t
{
    Mark = '(',
    EmptyTuple = ')',
    Stop = '.',
    BinFloat = 'G',
    BinInt = 'J',
    BinInt1 = 'K',
    BinInt2 = 'M',
    None = 'N',
    BinPersId = 'Q',
    Reduce = 'R',
    BinUnicode = 'X',
    EmptyList = ']',
    Append = 'a',
    Build = 'b',
    Global = 'c',
    Appends = 'e',
    BinGet = 'h',
    LongBinGet = 'j',
    BinPut = 'q',
    LongBinPut = 'r',
    Tuple = 't',
    SetItems = 'u',
    EmptyDict = '}',
    Proto = 0x80,
    Tuple1 = 0x85,
    Tuple2 = 0x86,
    Tuple3 = 0x87,
    NewTrue = 0x88,
    NewFalse = 0x89,
};

enum class Kind
{
    // Something that the weights do not need, so what it is does not matter.
    Other,
    // Made by a known name. Nothing was created: this only remembers that something would be here.
    Object,
    Integer,
    Text,
    Name,
    Tuple,
    List,
    // items has each key followed by its value.
    Dictionary,
    // text is the entry, and number is how many values it has.
    Storage,
    // items are the storage and the tuple with the shape.
    Tensor,
};

using Index = std::uint32_t;

// Values point to each other by index, so that neither reading nor freeing them ever recurses, however deep they are.
struct Value
{
    Kind kind = Kind::Other;
    std::int64_t number = 0;
    std::string_view text;
    std::vector<Index> items;
};

class Pickle
{
  public:
    explicit Pickle(Bytes bytes) : input_(bytes)
    {
        if (input_.number(1) != Proto || input_.number(1) != 2)
            damaged("The pickle is not of the expected version");
        while (step())
            ;
        if (!input_.atEnd() || !marks_.empty() || stack_.size() != 1)
            damaged("The pickle does not end where it should");
        root_ = stack_.back();
    }

    const Value &root() const
    {
        return values_[root_];
    }

    const Value &operator[](Index index) const
    {
        return values_[index];
    }

  private:
    void push(Value value)
    {
        values_.push_back(std::move(value));
        stack_.push_back(static_cast<Index>(values_.size() - 1));
    }

    void push(Kind kind)
    {
        Value value;
        value.kind = kind;
        push(std::move(value));
    }

    void pushNumber(std::int64_t number)
    {
        Value value;
        value.kind = Kind::Integer;
        value.number = number;
        push(std::move(value));
    }

    // Nothing reaches below the last mark.
    void need(std::size_t count) const
    {
        if (stack_.size() - (marks_.empty() ? 0 : marks_.back()) < count)
            damaged("The pickle uses a value that is not there");
    }

    Index pop()
    {
        need(1);
        const auto index = stack_.back();
        stack_.pop_back();
        return index;
    }

    Value &top(Kind kind)
    {
        need(1);
        auto &value = values_[stack_.back()];
        if (value.kind != kind)
            damaged("The pickle puts something in the wrong place");
        return value;
    }

    std::vector<Index> popMany(std::size_t count)
    {
        need(count);
        const auto first = stack_.end() - static_cast<std::ptrdiff_t>(count);
        std::vector<Index> items(first, stack_.end());
        stack_.erase(first, stack_.end());
        return items;
    }

    std::vector<Index> popToMark()
    {
        if (marks_.empty())
            damaged("The pickle has no mark to go back to");
        auto items = popMany(stack_.size() - marks_.back());
        marks_.pop_back();
        return items;
    }

    void pushTuple(std::vector<Index> items)
    {
        Value value;
        value.kind = Kind::Tuple;
        value.items = std::move(items);
        push(std::move(value));
    }

    void remember(std::uint32_t place)
    {
        need(1);
        // Python fills the places in order, so a gap is damage and not a reason to take memory.
        if (place > memo_.size())
            damaged("The pickle skips a place of its memory");
        if (place == memo_.size())
            memo_.push_back(stack_.back());
        else
            memo_[place] = stack_.back();
    }

    void recall(std::uint32_t place)
    {
        if (place >= memo_.size())
            damaged("The pickle recalls something that it did not keep");
        stack_.push_back(memo_[place]);
    }

    void pushName()
    {
        const auto module = input_.line();
        const auto name = input_.line();
        const auto known =
            std::ranges::find_if(kNames, [&](const auto &each) { return each.module == module && each.name == name; });
        if (known == kNames.end())
            refuse(CheckpointProblem::Forbidden, "The pickle uses a name that is not allowed");
        Value value;
        value.kind = Kind::Name;
        value.number = static_cast<std::int64_t>(known->value);
        push(std::move(value));
    }

    bool isName(Index index, Name name) const
    {
        const auto &value = values_[index];
        return value.kind == Kind::Name && value.number == static_cast<std::int64_t>(name);
    }

    bool isText(Index index, std::string_view text) const
    {
        return values_[index].kind == Kind::Text && values_[index].text == text;
    }

    // ("storage", HalfStorage, entry, "cpu", number of values)
    void pushStorage()
    {
        const auto &parts = values_[pop()];
        if (parts.kind != Kind::Tuple || parts.items.size() != 5 || !isText(parts.items[0], "storage") ||
            !isName(parts.items[1], Name::HalfStorage) || values_[parts.items[2]].kind != Kind::Text ||
            !isText(parts.items[3], "cpu") || values_[parts.items[4]].kind != Kind::Integer)
            damaged("The checkpoint keeps its values in an unknown way");
        Value value;
        value.kind = Kind::Storage;
        value.text = values_[parts.items[2]].text;
        value.number = values_[parts.items[4]].number;
        push(std::move(value));
    }

    void reduce()
    {
        const auto arguments = pop();
        const auto callable = pop();
        if (values_[arguments].kind != Kind::Tuple || values_[callable].kind != Kind::Name)
            damaged("The pickle calls something that cannot be called");
        if (isName(callable, Name::RebuildTensor))
            pushTensor(arguments);
        else if (isName(callable, Name::Model) || isName(callable, Name::HalfStorage))
            damaged("The pickle calls something that is only a name");
        else
            push(Kind::Object);
    }

    // (storage, first value, shape, distance between values in each direction, ...)
    void pushTensor(Index arguments)
    {
        const auto &parts = values_[arguments].items;
        if (parts.size() != 6 || values_[parts[0]].kind != Kind::Storage || values_[parts[1]].kind != Kind::Integer ||
            values_[parts[1]].number != 0 || values_[parts[2]].kind != Kind::Tuple ||
            values_[parts[3]].kind != Kind::Tuple)
            damaged("A tensor is described in an unknown way");
        const auto &shape = values_[parts[2]].items;
        const auto &strides = values_[parts[3]].items;
        if (shape.size() != strides.size())
            damaged("A tensor has more directions than sizes");
        const auto count = values_[parts[0]].number;
        std::int64_t product = 1;
        for (auto i = shape.size(); i-- > 0;)
        {
            const auto &size = values_[shape[i]];
            const auto &stride = values_[strides[i]];
            // The product is at most count, which has 32 bits, and so is each size. Together they fit in 64.
            if (size.kind != Kind::Integer || stride.kind != Kind::Integer || size.number < 1 ||
                stride.number != product || size.number > count / product)
                damaged("A tensor does not match its values");
            product *= size.number;
        }
        if (product != count)
            damaged("A tensor does not match its values");
        Value value;
        value.kind = Kind::Tensor;
        value.items = {parts[0], parts[2]};
        push(std::move(value));
    }

    bool step()
    {
        switch (input_.number(1))
        {
        case Mark:
            marks_.push_back(stack_.size());
            return true;
        case Stop:
            return false;
        case None:
        case NewTrue:
        case NewFalse:
            push(Kind::Other);
            return true;
        case BinFloat:
            input_.take(8);
            push(Kind::Other);
            return true;
        case BinInt:
            pushNumber(std::bit_cast<std::int32_t>(input_.number(4)));
            return true;
        case BinInt1:
            pushNumber(input_.number(1));
            return true;
        case BinInt2:
            pushNumber(input_.number(2));
            return true;
        case BinUnicode: {
            Value value;
            value.kind = Kind::Text;
            const auto size = input_.number(4);
            value.text = asText(input_.take(size));
            push(std::move(value));
            return true;
        }
        case EmptyTuple:
            push(Kind::Tuple);
            return true;
        case Tuple1:
            pushTuple(popMany(1));
            return true;
        case Tuple2:
            pushTuple(popMany(2));
            return true;
        case Tuple3:
            pushTuple(popMany(3));
            return true;
        case Tuple:
            pushTuple(popToMark());
            return true;
        case EmptyList:
            push(Kind::List);
            return true;
        case Append:
            pop();
            top(Kind::List);
            return true;
        case Appends:
            popToMark();
            top(Kind::List);
            return true;
        case EmptyDict:
            push(Kind::Dictionary);
            return true;
        case SetItems: {
            const auto items = popToMark();
            auto &dictionary = top(Kind::Dictionary);
            if (items.size() % 2 != 0)
                damaged("The pickle has a key without a value");
            dictionary.items.insert(dictionary.items.end(), items.begin(), items.end());
            return true;
        }
        case Build:
            pop();
            top(Kind::Object);
            return true;
        case Global:
            pushName();
            return true;
        case Reduce:
            reduce();
            return true;
        case BinPersId:
            pushStorage();
            return true;
        case BinPut:
            remember(input_.number(1));
            return true;
        case LongBinPut:
            remember(input_.number(4));
            return true;
        case BinGet:
            recall(input_.number(1));
            return true;
        case LongBinGet:
            recall(input_.number(4));
            return true;
        case Proto:
            damaged("The pickle starts twice");
        default:
            refuse(CheckpointProblem::Forbidden, "The pickle uses an opcode that is not allowed");
        }
    }

    Cursor input_;
    std::vector<Value> values_;
    std::vector<Index> stack_, memo_;
    std::vector<std::size_t> marks_; // the size of the stack at each one
    Index root_ = 0;
};

float fromHalf(std::uint32_t half)
{
    const auto sign = (half & 0x8000U) << 16;
    const auto exponent = half >> 10 & 0x1FU;
    const auto fraction = half & 0x3FFU;
    if (exponent == 0x1FU)
        damaged("A weight is not finite");
    if (exponent == 0)
    {
        const auto small = static_cast<float>(fraction) * 0x1p-24f;
        return sign != 0 ? -small : small;
    }
    // The exponent of a half is off by 15 and the one of a float by 127.
    return std::bit_cast<float>(sign | (exponent + 112) << 23 | fraction << 13);
}

// The value of a key, which must be there once.
const Value &find(const Pickle &pickle, const Value &dictionary, std::string_view key)
{
    std::optional<Index> found;
    for (std::size_t i = 0; i < dictionary.items.size(); i += 2)
        if (const auto &each = pickle[dictionary.items[i]]; each.kind == Kind::Text && each.text == key)
        {
            if (found)
                damaged("The checkpoint has two lists of weights");
            found = dictionary.items[i + 1];
        }
    if (!found)
        damaged("The checkpoint has no weights");
    return pickle[*found];
}

std::map<std::string, Tensor> readWeights(const Entries &entries, const CheckpointLimits &limits)
{
    const auto pickled = entries.find("archive/data.pkl");
    if (pickled == entries.end())
        damaged("The checkpoint has no pickle");
    if (pickled->second.size() > limits.pickleBytes)
        refuse(CheckpointProblem::TooLarge, "The pickle is too large");
    const Pickle pickle(pickled->second);
    if (pickle.root().kind != Kind::Dictionary)
        damaged("The checkpoint is not a list of names");
    const auto &state = find(pickle, pickle.root(), "state");
    if (state.kind != Kind::Dictionary)
        damaged("The weights are not a list of names");

    std::map<std::string, Tensor> weights;
    std::uint64_t left = limits.values;
    for (std::size_t i = 0; i < state.items.size(); i += 2)
    {
        const auto &name = pickle[state.items[i]];
        const auto &described = pickle[state.items[i + 1]];
        if (name.kind != Kind::Text || described.kind != Kind::Tensor)
            damaged("A weight has no name or no values");
        const auto &storage = pickle[described.items[0]];
        const auto count = static_cast<std::uint64_t>(storage.number);
        if (count > left)
            refuse(CheckpointProblem::TooLarge, "The checkpoint has too many values");
        left -= count;
        const auto entry = entries.find("archive/data/" + std::string(storage.text));
        if (entry == entries.end() || entry->second.size() != 2 * count)
            damaged("The values of a weight are not all there");

        Tensor tensor;
        for (const auto size : pickle[described.items[1]].items)
            tensor.shape.push_back(pickle[size].number);
        const auto bytes = entry->second;
        tensor.values.resize(static_cast<std::size_t>(count));
        for (std::size_t at = 0; at < tensor.values.size(); ++at)
            tensor.values[at] = fromHalf(bytes[2 * at] | std::uint32_t{bytes[2 * at + 1]} << 8);
        if (!weights.emplace(std::string(name.text), std::move(tensor)).second)
            damaged("Two weights have the same name");
    }
    return weights;
}

// Reads the file once. Whatever happens to it afterwards does not matter.
std::vector<std::uint8_t> readFile(const std::filesystem::path &path, std::uint64_t largest)
{
    media::detail::SourceFile file;
    std::string message;
    if (!file.open(path, message))
        throw CheckpointError(CheckpointProblem::Missing, message);
    if (file.size() > largest)
        refuse(CheckpointProblem::TooLarge, "The checkpoint is too large");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(file.size()));
    std::size_t done = 0;
    for (std::size_t got = 0; done < bytes.size(); done += got)
    {
        if (!file.read(bytes.data() + done, bytes.size() - done, got, message))
            throw CheckpointError(CheckpointProblem::Missing, message);
        if (got == 0)
            break;
    }
    bytes.resize(done);
    return bytes;
}
} // namespace

std::map<std::string, Tensor> parseCheckpoint(std::span<const std::uint8_t> bytes, std::string_view sha256,
                                              const CheckpointLimits &limits)
{
    if (bytes.size() > limits.fileBytes)
        refuse(CheckpointProblem::TooLarge, "The checkpoint is too large");
    media::detail::Sha256 hash;
    hash.update(bytes.data(), bytes.size());
    if (hash.hexDigest() != sha256)
        refuse(CheckpointProblem::WrongHash, "The file is not the expected checkpoint");
    return readWeights(readZip(bytes), limits);
}

std::map<std::string, Tensor> readCheckpoint(const std::filesystem::path &path, std::string_view sha256,
                                             const CheckpointLimits &limits)
{
    return parseCheckpoint(readFile(path, limits.fileBytes), sha256, limits);
}
} // namespace deejai::separator
