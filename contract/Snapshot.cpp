#include "Snapshot.h"
#include "Json.h"
#include <utility>
namespace deejai::wire
{
namespace
{
Object item(const MediaItem &m)
{
    return {{"id", m.id}, {"path", m.path}, {"hash", m.hash}, {"durationSamples", m.durationSamples}};
}
Object item(const Clip &c)
{
    return {{"id", c.id},
            {"mediaId", c.mediaId},
            {"startBeat", c.startBeat},
            {"lengthSamples", c.lengthSamples},
            {"sourceOffsetSamples", c.sourceOffsetSamples},
            {"fadeInBeats", c.fadeInBeats},
            {"fadeOutBeats", c.fadeOutBeats}};
}
Object item(const Effect &e)
{
    Object params;
    for (auto &[name, value] : e.params)
        params.emplace(name, value);
    return {{"id", e.id}, {"type", e.type}, {"params", std::move(params)}};
}
template <class T> Array items(const std::vector<T> &values);
template <class T> Object channel(const T &t)
{
    auto &m = t.mixer;
    Object mixer{{"volumeDb", m.volumeDb}, {"pan", m.pan}, {"mute", m.mute}, {"solo", m.solo}, {"output", m.output}};
    return {{"id", t.id}, {"name", t.name}, {"mixer", std::move(mixer)}, {"effects", items(t.effects)}};
}
Object item(const Track &t)
{
    auto o = channel(t);
    o.emplace("clips", items(t.clips));
    return o;
}
Object item(const Bus &b)
{
    return channel(b);
}
template <class T> Array items(const std::vector<T> &values)
{
    Array a;
    a.reserve(values.size());
    for (auto &v : values)
        a.emplace_back(item(v));
    return a;
}
} // namespace
Json snapshot(const ProjectSnapshot &p)
{
    auto &sig = p.tempo.timeSignature;
    return Object{{"formatVersion", p.formatVersion},
                  {"id", p.id},
                  {"name", p.name},
                  {"sampleRate", p.sampleRate},
                  {"tempo", Object{{"bpm", p.tempo.bpm}, {"timeSignature", Array{sig.numerator, sig.denominator}}}},
                  {"media", items(p.media)},
                  {"tracks", items(p.tracks)},
                  {"buses", items(p.buses)},
                  {"master", Object{{"volumeDb", p.master.volumeDb}, {"effects", items(p.master.effects)}}}};
}
} // namespace deejai::wire
