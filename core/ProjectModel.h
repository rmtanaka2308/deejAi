#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace deejai
{
using Id = std::string;

inline constexpr int kFormatVersion = 1;
inline constexpr std::string_view kMasterOutputId = "master";

inline constexpr int kMinSampleRate = 8000;
inline constexpr int kMaxSampleRate = 384000;
inline constexpr double kMinBpm = 20.0;
inline constexpr double kMaxBpm = 300.0;
inline constexpr int kMinTimeSignatureNumerator = 1;
inline constexpr int kMaxTimeSignatureNumerator = 32;
inline constexpr double kMinVolumeDb = -120.0;
inline constexpr double kMaxVolumeDb = 12.0;
inline constexpr double kMinPan = -1.0;
inline constexpr double kMaxPan = 1.0;
// The range that the time-stretch accepts, both ends included (media/TimeStretch.h).
inline constexpr double kMinClipSpeed = 2.0 / 3.0;
inline constexpr double kMaxClipSpeed = 3.0 / 2.0;
// Up and down, the same way.
inline constexpr int kMaxVoiceSemitones = 2;
inline constexpr int kMinClipPitchSemitones = -kMaxVoiceSemitones;
inline constexpr int kMaxClipPitchSemitones = kMaxVoiceSemitones;
// The four separated parts of a song, in the order of media::Stem.
inline constexpr std::size_t kStemCount = 4;
inline constexpr std::array<std::string_view, kStemCount> kStemNames{"vocals", "drums", "bass", "other"};
inline constexpr std::size_t kMaxStemLevelPointsPerStem = 1024;
// Louder and quieter. More than the volume of a track, because a quiet song can go over a loud one.
inline constexpr double kMaxMashupVolumeDb = 120.0;
// Fixed quantization grid for all doubles stored in the model so distinct
// stored values always differ by far more than JUCE juce::var's double
// comparison epsilon (~2.22e-16).
inline constexpr double kDoubleQuantizationStep = 1e-9;

struct TimeSignature
{
    int numerator = 4;
    int denominator = 4;

    bool operator==(const TimeSignature &) const = default;
};

struct Tempo
{
    double bpm = 120.0;
    TimeSignature timeSignature{};

    bool operator==(const Tempo &) const = default;
};

// A part of a song of the project, in samples of its media. The end is exclusive.
struct MashupExcerpt
{
    Id mediaId;
    std::int64_t startSample = 0, endSample = 0;

    bool operator==(const MashupExcerpt &) const = default;
};

// What the app made a mashup from (RF-40, ADR 0016). Its media has the whole sound, so this is not needed to play it.
struct MashupRecipe
{
    MashupExcerpt voice, base;
    // What made the voice follow the base. The base has the speed and the key of its song.
    double voiceSpeed = 1.0;
    int voiceSemitones = 0;
    // How much louder each part is than in its own song.
    double voiceVolumeDb = 0.0, baseVolumeDb = 0.0;
    // Whether it was made to play between its two songs: the first one leaves where the voice starts, and the second
    // one comes in where the base ended. Any other mashup is a song like the others.
    bool bridge = false;

    bool operator==(const MashupRecipe &) const = default;
};

struct MediaItem
{
    Id id;
    std::string path;
    std::string hash;
    std::int64_t durationSamples = 0;
    std::string title{};
    std::string artist{};
    // Only in a mashup that the app made. The first ones have none.
    std::optional<MashupRecipe> mashup{};

    bool operator==(const MediaItem &) const = default;
};

struct Mixer
{
    double volumeDb = 0.0;
    double pan = 0.0;
    bool mute = false;
    bool solo = false;
    Id output = std::string(kMasterOutputId);

    bool operator==(const Mixer &) const = default;
};

struct Effect
{
    Id id;
    std::string type;
    std::map<std::string, double> params;

    bool operator==(const Effect &) const = default;
};

struct StemLevelPoint
{
    std::int64_t sample = 0;
    double db = 0.0;

    bool operator==(const StemLevelPoint &) const = default;
};

// Volume of each separated part along the clip, in samples of the original media (ADR 0016).
// Empty map or missing part means 0 dB. Stored, but not heard yet.
using StemLevels = std::map<std::string, std::vector<StemLevelPoint>>;

struct Clip
{
    Id id;
    Id mediaId;
    double startBeat = 0.0;
    std::int64_t lengthSamples = 0;
    std::int64_t sourceOffsetSamples = 0;
    // Stored fades may exceed clip duration after split_clip, trim_clip, set_clip_speed,
    // or set_project_tempo; renderers and UI must clamp them to the clip length.
    double fadeInBeats = 0.0;
    double fadeOutBeats = 0.0;
    // How many times faster than the original the clip plays, at the same pitch. The length and the
    // offset stay in samples of the original: heardRange() in ClipTime.h says how long it is heard.
    double speed = 1.0;
    // How many semitones above the original the clip plays, for the same time. Stored, but not heard yet.
    int pitchSemitones = 0;
    // Volume envelope per separated part in original samples. Preserved across trim, split, duplicate, speed and pitch.
    StemLevels stemLevels{};

    bool operator==(const Clip &) const = default;
};

struct AutomationPoint
{
    double beat = 0.0;
    double value = 0.0;

    bool operator==(const AutomationPoint &) const = default;
};

struct AutomationCurve
{
    // "volumeDb", or "<effect id>.<parameter>" for an effect of the same channel.
    std::string param;
    // Never empty, on the numeric grid and in strictly increasing beat order.
    std::vector<AutomationPoint> points;

    bool operator==(const AutomationCurve &) const = default;
};

struct Track
{
    Id id;
    std::string name;
    Mixer mixer{};
    std::vector<Effect> effects;
    std::vector<Clip> clips;
    std::vector<AutomationCurve> automation{};

    bool operator==(const Track &) const = default;
};

struct Bus
{
    Id id;
    std::string name;
    Mixer mixer{};
    std::vector<Effect> effects;

    bool operator==(const Bus &) const = default;
};

struct Master
{
    double volumeDb = 0.0;
    std::vector<Effect> effects;
    std::vector<AutomationCurve> automation{};

    bool operator==(const Master &) const = default;
};

enum class TransitionType
{
    Cut,
    Fade,
    Crossfade,
    BassSwap,
};

// How a song gives way to the next one (ADR 0009). It is only a record for whoever edits the mix: the sound comes from
// the clips, the fades and the curves, and the engine ignores it. It may join clips that no longer sound together,
// because only dividing or removing a clip changes it.
struct Transition
{
    Id id;
    TransitionType type = TransitionType::Cut;
    // Each clip leaves through at most one transition and enters through at most one.
    Id fromClipId;
    Id toClipId;
    // For how many beats of the outgoing song both sound: 0 in a cut, 2, 4 or 8 in a fade, more than 0 in the others.
    double lengthBeats = 0.0;

    bool operator==(const Transition &) const = default;
};

// The transition that the person chose for two songs in a row (ADR 0013). It only counts while the entry right before
// is `previousEntryId`. Otherwise it waits, in case the two songs meet again.
struct ChosenTransition
{
    TransitionType type = TransitionType::Cut;
    // For how many beats of the outgoing song both sound, with the rules of Transition::lengthBeats.
    double beats = 0.0;
    // Always another entry of the queue.
    Id previousEntryId;

    bool operator==(const ChosenTransition &) const = default;
};

// A song of the Sala (ADR 0010), from the moment when the person chooses the file. The queue has all of them in the
// order in which they play, also the ones already heard. Which one plays now comes from the playback position.
struct QueueEntry
{
    // Of the place in the queue, because the same song can be there twice.
    Id id;
    // Never the folder: the project may be shared, and the folder says who made it.
    std::string fileName;
    // The person chose this place, so ordering the queue by itself leaves it there.
    bool fixed = false;
    // Absent until the file is read.
    std::optional<Id> mediaId{};
    // The part of the mix that plays it, always from the same media. Absent while the song is not in the mix. At most
    // one entry has each clip.
    std::optional<Id> clipId{};
    // How this song comes in. Absent while the app chooses.
    std::optional<ChosenTransition> chosenTransition{};
    // The entry that already played and that the person put back in the queue as this one (#285). The old one stays,
    // because the mix has what was heard, and the screen no longer shows it among the songs that played. Always another
    // entry, and each one is replaced by one at most.
    std::optional<Id> replacesEntryId{};

    bool operator==(const QueueEntry &) const = default;
};

struct ProjectSnapshot
{
    int formatVersion = kFormatVersion;
    Id id;
    std::string name = "Untitled";
    int sampleRate = 48000;
    Tempo tempo{};
    std::vector<MediaItem> media;
    std::vector<Track> tracks;
    std::vector<Bus> buses;
    Master master{};
    std::vector<Transition> transitions{};
    std::vector<QueueEntry> queue{};
    bool queueShuffle = false;

    bool operator==(const ProjectSnapshot &) const = default;
};

struct ProjectInit
{
    Id id;
    std::string name = "Untitled";
    int sampleRate = 48000;
    double bpm = 120.0;
    TimeSignature timeSignature{};
};

struct EffectParamSpec
{
    std::string_view name;
    double minValue = 0.0;
    double maxValue = 0.0;
    double defaultValue = 0.0;
    bool acceptsCurve = false;
};

struct EffectTypeSpec
{
    std::string_view type;
    std::vector<EffectParamSpec> params;
};

const std::vector<EffectTypeSpec> &effectTypes();
const EffectTypeSpec *findEffectType(std::string_view type);
const EffectParamSpec *findEffectParam(const EffectTypeSpec &spec, std::string_view paramName);

// Returns a canonical lowercase hyphenated UUID (8-4-4-4-12).
Id generateId();

// Validates canonical lowercase hyphenated UUID format (8-4-4-4-12 hex).
bool isValidUuid(std::string_view id);

bool isValidTimeSignatureDenominator(int denominator);

// Converts a sample count to beats at the given sample rate and BPM.
// Returns std::nullopt if inputs are invalid or the result is non-finite.
std::optional<double> samplesToBeats(std::int64_t samples, int sampleRate, double bpm);

// Normalizes -0.0 to +0.0 without changing other values.
double normalizeZero(double value);

// Quantizes a finite double to the fixed 1e-9 model grid (and normalizes -0.0
// to +0.0) so ValueTree/juce::var epsilon comparisons never silently drop writes
// or desynchronize undo/redo. Values whose magnitude is large enough that the
// IEEE-754 double spacing already approaches/exceeds the grid are kept as-is to
// avoid overflow or precision loss.
double quantizeDouble(double value);
} // namespace deejai
