// Reading the official weights without running them (#435, ADR 0015). Every file here is made by the test.
#include "Checkpoint.h"
#include "Sha256.h"
#include "TempFolder.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <fstream>
#include <optional>

using namespace deejai::separator;

namespace
{
std::string little(std::uint64_t value, int bytes)
{
    std::string text;
    for (int i = 0; i < bytes; ++i)
        text += static_cast<char>(value >> (8 * i));
    return text;
}

std::uint32_t crc32(const std::string &data)
{
    std::uint32_t crc = 0xFFFFFFFFU;
    for (const char letter : data)
    {
        crc ^= static_cast<std::uint8_t>(letter);
        for (int bit = 0; bit < 8; ++bit)
            crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320U : 0U);
    }
    return ~crc;
}

struct Entry
{
    std::string name, data;
    int method = 0;
    std::uint32_t claimedSize = 0; // 0 is the real one
};

// Like torch.save: no compression, sizes after the data, data aligned to 64 bytes, and the ending written twice, first
// in 64 bits.
std::string zip(const std::vector<Entry> &entries, bool wideEnding = true)
{
    std::string file, directory;
    for (const auto &entry : entries)
    {
        const auto offset = file.size();
        const auto size = entry.claimedSize ? entry.claimedSize : static_cast<std::uint32_t>(entry.data.size());
        const auto sizes = little(crc32(entry.data), 4) + little(size, 4) + little(size, 4);
        const auto padding = (64 - (offset + 30 + entry.name.size() + 4) % 64) % 64;
        const auto head = little(0, 2) + little(0x0808, 2) + little(entry.method, 2) + little(0, 4);
        file += "PK\3\4" + head + little(0, 12) + little(entry.name.size(), 2) + little(4 + padding, 2) + entry.name +
                "FB" + little(padding, 2) + std::string(padding, 'Z') + entry.data + "PK\7\b" + sizes;
        directory += "PK\1\2" + little(0, 2) + head + sizes + little(entry.name.size(), 2) + little(0, 12) +
                     little(offset, 4) + entry.name;
    }
    const auto start = file.size();
    const auto sizes = little(directory.size(), 8) + little(start, 8);
    const auto wide = "PK\6\6" + little(44, 8) + little(0x2D001E, 4) + little(0, 8) + little(entries.size(), 8) +
                      little(entries.size(), 8) + sizes + "PK\6\7" + little(0, 4) +
                      little(start + directory.size(), 8) + little(1, 4);
    return file + directory + (wideEnding ? wide : "") + "PK\5\6" + little(0, 4) + little(entries.size(), 2) +
           little(entries.size(), 2) + little(directory.size(), 4) + little(start, 4) + little(0, 2);
}

// The opcodes that the official file has.
std::string text(const std::string &value)
{
    return "X" + little(value.size(), 4) + value;
}
std::string integer(std::uint32_t value)
{
    return "J" + little(value, 4);
}
std::string global(const std::string &module, const std::string &name)
{
    return "c" + module + "\n" + name + "\n";
}
std::string tuple(const std::vector<std::uint32_t> &values)
{
    std::string items = "(";
    for (const auto value : values)
        items += integer(value);
    return items + "t";
}

struct TensorText
{
    std::string name = "layer.weight", storage = "0", type = "HalfStorage";
    std::uint32_t count = 6, offset = 0;
    std::vector<std::uint32_t> shape{2, 3}, stride{3, 1};

    std::string pickled() const
    {
        return text(name) + global("torch._utils", "_rebuild_tensor_v2") + "((" + text("storage") +
               global("torch", type) + text(storage) + text("cpu") + integer(count) + "tQ" + integer(offset) +
               tuple(shape) + tuple(stride) + "\x89" + global("collections", "OrderedDict") + ")RtR";
    }
};

// {"klass": HTDemucs, "kwargs": {"segment": Fraction("39/5")}, "state": {...}, <more>}
std::string pickle(const std::vector<TensorText> &tensors, const std::string &more = "")
{
    std::string state;
    for (const auto &tensor : tensors)
        state += tensor.pickled();
    return "\x80\x02}q" + std::string(1, '\0') + "(" + text("klass") + global("demucs.htdemucs", "HTDemucs") +
           text("kwargs") + "}(" + text("segment") + global("fractions", "Fraction") + text("39/5") + "\x85R" + "u" +
           text("state") + "}(" + state + "u" + more + "u.";
}

// 1, -2, 0.5, the smallest and the largest value of a half, and -0.
const std::string kHalves = little(0x3C00, 2) + little(0xC000, 2) + little(0x3800, 2) + little(0x0001, 2) +
                            little(0x7BFF, 2) + little(0x8000, 2);

std::string checkpoint(const std::string &pickled, const std::string &storage = kHalves)
{
    return zip({{"archive/data.pkl", pickled}, {"archive/data/0", storage}, {"archive/version", "3\n"}});
}

std::string hashOf(const std::string &bytes)
{
    deejai::media::detail::Sha256 hash;
    hash.update(bytes.data(), bytes.size());
    return hash.hexDigest();
}

// What readCheckpoint does after reading the file. The tests with thousands of files use it, because writing each one
// takes most of a minute on Windows.
std::map<std::string, Tensor> parse(const std::string &bytes)
{
    return parseCheckpoint({reinterpret_cast<const std::uint8_t *>(bytes.data()), bytes.size()}, hashOf(bytes));
}

std::optional<CheckpointProblem> parsingProblem(const std::string &bytes)
{
    try
    {
        parse(bytes);
        return std::nullopt;
    }
    catch (const CheckpointError &error)
    {
        return error.problem();
    }
}

class Reader
{
  public:
    // With the hash of the file as it is, so that only what is inside can be refused.
    std::map<std::string, Tensor> read(const std::string &bytes, const CheckpointLimits &limits = {})
    {
        return read(bytes, hashOf(bytes), limits);
    }

    std::map<std::string, Tensor> read(const std::string &bytes, const std::string &hash,
                                       const CheckpointLimits &limits = {})
    {
        const auto path = folder_.path() / "weights.th";
        std::ofstream(path, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        return readCheckpoint(path, hash, limits);
    }

    template <typename... Arguments> std::optional<CheckpointProblem> problem(const Arguments &...arguments)
    {
        try
        {
            read(arguments...);
            return std::nullopt;
        }
        catch (const CheckpointError &error)
        {
            return error.problem();
        }
    }

    const std::filesystem::path &folder() const
    {
        return folder_.path();
    }

  private:
    test::TempFolder folder_;
};
} // namespace

TEST_CASE("The tensors come out with their names, shapes and exact values", "[checkpoint]")
{
    TensorText second;
    second.name = "layer.scale";
    second.storage = "1";
    second.count = 1;
    second.shape = second.stride = {1};
    // What comes after the weights in the official file: numbers of the training, which are read and thrown away.
    const auto more = text("metrics") + "}(" + text("sdr") + global("numpy.core.multiarray", "scalar") +
                      global("numpy", "dtype") + text("f8") + "\x89\x88\x87R" + global("_codecs", "encode") +
                      text("12345678") + text("latin1") + "\x86R\x86Ru";
    const auto bytes = zip({{"archive/data.pkl", pickle({TensorText{}, second}, more)},
                            {"archive/data/0", kHalves},
                            {"archive/data/1", little(0x3555, 2)},
                            {"archive/version", "3\n"}});
    const auto tensors = Reader().read(bytes);

    REQUIRE(tensors.size() == 2);
    const auto &weight = tensors.at("layer.weight");
    CHECK(weight.shape == std::vector<std::int64_t>{2, 3});
    CHECK(weight.values == std::vector<float>{1.0f, -2.0f, 0.5f, std::ldexp(1.0f, -24), 65504.0f, 0.0f});
    CHECK(std::signbit(weight.values[5]));
    CHECK(tensors.at("layer.scale").values == std::vector<float>{0x1.554p-2f});
}

TEST_CASE("A checkpoint without the ending in 64 bits is the same", "[checkpoint]")
{
    const std::vector<Entry> entries{{"archive/data.pkl", pickle({TensorText{}})}, {"archive/data/0", kHalves}};
    CHECK(Reader().read(zip(entries, false)).at("layer.weight").values.size() == 6);
}

TEST_CASE("The two endings of a checkpoint have to say the same", "[checkpoint]")
{
    Reader reader;
    const auto good = checkpoint(pickle({TensorText{}}));
    REQUIRE_FALSE(reader.problem(good).has_value());
    const auto record = good.size() - 22 - 76;
    REQUIRE(good.compare(record, 4, "PK\6\6") == 0);
    // Every byte of the record and of its locator, except the versions, which say nothing about where things are.
    for (std::size_t i = 0; i < 76; ++i)
    {
        if (i >= 12 && i < 16)
            continue;
        CAPTURE(i);
        auto wrong = good;
        wrong[record + i] ^= 1;
        CHECK(reader.problem(wrong) == CheckpointProblem::Damaged);
    }
}

TEST_CASE("Only the expected file is interpreted", "[checkpoint]")
{
    Reader reader;
    const auto good = checkpoint(pickle({TensorText{}}));
    CHECK(reader.problem(good, std::string(64, '0')) == CheckpointProblem::WrongHash);
    // Not even a dangerous one gets further.
    const auto evil = checkpoint("\x80\x02" + global("os", "system") + text("x") + "\x85R.");
    CHECK(reader.problem(evil, hashOf(good)) == CheckpointProblem::WrongHash);
    CHECK(reader.problem(std::string(), hashOf(good)) == CheckpointProblem::WrongHash);

    CHECK_THROWS_AS(readCheckpoint(reader.folder() / "none.th", hashOf(good)), CheckpointError);
    try
    {
        readCheckpoint(reader.folder() / "none.th", hashOf(good));
    }
    catch (const CheckpointError &error)
    {
        CHECK(error.problem() == CheckpointProblem::Missing);
    }
}

TEST_CASE("A file cut anywhere is refused", "[checkpoint]")
{
    const auto good = checkpoint(pickle({TensorText{}}));
    REQUIRE_FALSE(parsingProblem(good));
    std::size_t accepted = 0;
    for (std::size_t size = 0; size < good.size(); ++size)
        accepted += parsingProblem(good.substr(0, size)) != CheckpointProblem::Damaged;
    CHECK(accepted == 0);

    // The same for the pickle alone, inside a whole ZIP.
    const auto pickled = pickle({TensorText{}});
    for (std::size_t size = 0; size < pickled.size(); ++size)
        accepted += !parsingProblem(checkpoint(pickled.substr(0, size)));
    CHECK(accepted == 0);
}

TEST_CASE("One wrong byte is refused or changes only a value, and never does more than that", "[checkpoint]")
{
    // With the right hash, which a real damaged file does not have.
    const auto good = checkpoint(pickle({TensorText{}}));
    for (std::size_t at = 0; at < good.size(); ++at)
        for (const int change : {0x01, 0x80, 0xFF})
        {
            auto bytes = good;
            bytes[at] = static_cast<char>(bytes[at] ^ change);
            CAPTURE(at, change);
            try
            {
                for (const auto &[name, tensor] : parse(bytes))
                    REQUIRE(tensor.values.size() <= 6);
            }
            catch (const CheckpointError &)
            {
                // Any other exception fails the test.
            }
        }
}

TEST_CASE("Names and opcodes outside the closed list are refused", "[checkpoint]")
{
    Reader reader;
    const auto inside = [&](const std::string &value) {
        return reader.problem(checkpoint(pickle({TensorText{}}, text("more") + value)));
    };
    // The value goes in the same place in all of them, and there a harmless one is accepted.
    REQUIRE_FALSE(inside("N"));

    CHECK(inside(global("os", "system") + text("echo") + "\x85R") == CheckpointProblem::Forbidden);
    CHECK(inside(global("nt", "system") + text("echo") + "\x85R") == CheckpointProblem::Forbidden);
    CHECK(inside(global("builtins", "eval") + text("1") + "\x85R") == CheckpointProblem::Forbidden);
    CHECK(inside(global("torch", "load")) == CheckpointProblem::Forbidden);
    // Known halves in another pair.
    CHECK(inside(global("numpy", "HalfStorage")) == CheckpointProblem::Forbidden);
    CHECK(inside(global("_codecs", "decode")) == CheckpointProblem::Forbidden);

    const std::string shortText = "\x8c\x02";
    CHECK(inside(shortText + "os" + shortText + "ls" + "\x93") == CheckpointProblem::Forbidden);     // STACK_GLOBAL
    CHECK(inside("(ios\nsystem\n") == CheckpointProblem::Forbidden);                                 // INST
    CHECK(inside("(" + global("collections", "OrderedDict") + "o") == CheckpointProblem::Forbidden); // OBJ
    CHECK(inside(global("collections", "OrderedDict") + ")\x81") == CheckpointProblem::Forbidden);   // NEWOBJ
    CHECK(inside("\x82\x01") == CheckpointProblem::Forbidden);                                       // EXT1
    CHECK(inside("\x95" + little(1, 8) + "N") == CheckpointProblem::Forbidden);                      // FRAME
    CHECK(inside("I1\n") == CheckpointProblem::Forbidden);                                           // INT
}

TEST_CASE("Sizes that do not match what is there are refused before any memory is taken", "[checkpoint]")
{
    Reader reader;
    const auto tensor = [&](auto change) {
        TensorText text;
        change(text);
        return reader.problem(checkpoint(pickle({text})));
    };
    const auto refused = [](std::optional<CheckpointProblem> problem) {
        return problem == CheckpointProblem::TooLarge || problem == CheckpointProblem::Damaged;
    };
    constexpr std::uint32_t huge = 0x7FFFFFFF;

    CHECK(refused(tensor([](auto &t) { t.shape = {huge, huge}; })));
    // The product goes around 64 bits and comes back as 0.
    CHECK(refused(tensor([](auto &t) {
        t.shape = {1U << 30, 1U << 30, 16};
        t.stride = {16U << 30, 16, 1};
    })));
    CHECK(refused(tensor([](auto &t) { t.count = huge; })));
    CHECK(refused(tensor([](auto &t) { t.count = 7; })));
    CHECK(refused(tensor([](auto &t) { t.count = 0xFFFFFFFA; })));
    CHECK(refused(tensor([](auto &t) { t.offset = 1; })));
    CHECK(refused(tensor([](auto &t) { t.offset = 0xFFFFFFFF; })));
    CHECK(refused(tensor([](auto &t) { t.shape = {2, 0xFFFFFFFD}; })));
    CHECK(refused(tensor([](auto &t) { t.stride = {1, 2}; })));
    CHECK(refused(tensor([](auto &t) { t.stride = {1}; })));
    CHECK(refused(tensor([](auto &t) { t.storage = "9"; })));
    CHECK(refused(tensor([](auto &t) { t.storage = "../version"; })));

    const auto more = [&](const std::string &value) {
        return reader.problem(checkpoint(pickle({TensorText{}}, text("more") + value)));
    };
    CHECK(refused(more("X" + little(0xFFFFFFFF, 4) + "a"))); // a text of 4 GB
    CHECK(refused(more("Nr" + little(0xFFFFFFFF, 4))));      // the last place of a memo of 4 billion
    CHECK(refused(more("j" + little(0xFFFFFFFF, 4))));       // and reading it
    CHECK(refused(more(std::string(900'000, '(') + "N")));   // marks inside marks
    CHECK(refused(more(std::string(2'000'000, '}') + "N"))); // a pickle that is too long

    const auto pickled = pickle({TensorText{}});
    CHECK(refused(reader.problem(zip({{"archive/data.pkl", pickled}, {"archive/data/0", kHalves, 0, 0xFFFFFFF0}}))));
    CHECK(refused(reader.problem(zip({{"archive/data.pkl", pickled, 0, 0xFFFFFFF0}, {"archive/data/0", kHalves}}))));
    // Compressed, which the official one never is.
    CHECK(refused(reader.problem(zip({{"archive/data.pkl", pickled}, {"archive/data/0", kHalves, 8}}))));
    CHECK(refused(reader.problem(zip({{"archive/data/0", kHalves}}))));

    const auto good = checkpoint(pickled);
    CheckpointLimits limits;
    limits.fileBytes = good.size() - 1;
    CHECK(reader.problem(good, limits) == CheckpointProblem::TooLarge);
    limits = {};
    limits.pickleBytes = pickled.size() - 1;
    CHECK(reader.problem(good, limits) == CheckpointProblem::TooLarge);
    limits = {};
    limits.values = 5;
    CHECK(reader.problem(good, limits) == CheckpointProblem::TooLarge);
}

TEST_CASE("Weights that repeat or are not finite are refused", "[checkpoint]")
{
    Reader reader;
    CHECK(reader.problem(checkpoint(pickle({TensorText{}, TensorText{}}))) == CheckpointProblem::Damaged);
    const auto pickled = pickle({TensorText{}});
    CHECK(reader.problem(checkpoint(pickled, kHalves.substr(0, 10) + little(0x7C00, 2))) == CheckpointProblem::Damaged);
    CHECK(reader.problem(checkpoint(pickled, kHalves.substr(0, 10) + little(0x7E00, 2))) == CheckpointProblem::Damaged);
    CHECK(reader.problem(
              zip({{"archive/data.pkl", pickled}, {"archive/data/0", kHalves}, {"archive/data/0", kHalves}})) ==
          CheckpointProblem::Damaged);
}

TEST_CASE("Values inside values, however deep, do not end the stack of the program", "[checkpoint]")
{
    // Harmless ones, so it is all right to accept them.
    Reader reader;
    CHECK_FALSE(reader.problem(checkpoint(pickle({TensorText{}}, text("more") + "N" + std::string(900'000, '\x85')))));
}
