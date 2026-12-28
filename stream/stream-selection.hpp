#pragma once
#include <gst/gst.h>
#include <numeric>

namespace camera
{
// Pad-local state, called only by the native streaming thread. No timer or queue.
class StreamSelection
{
    guint every_, phase_ = 0;

  public:
    explicit StreamSelection(guint every) : every_(every) { g_assert(every >= 1); }
    static GstPadProbeReturn probe(GstPad *, GstPadProbeInfo *info, gpointer data)
    {
        auto &s = *static_cast<StreamSelection *>(data);
        if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) {
            const bool keep = s.phase_ == 0;
            s.phase_ = (s.phase_ + 1) % s.every_; // bounded, independent of timestamp/offset wraps
            return keep ? GST_PAD_PROBE_OK : GST_PAD_PROBE_DROP;
        }
        auto *event = GST_PAD_PROBE_INFO_EVENT(info);
        if (GST_EVENT_TYPE(event) == GST_EVENT_STREAM_START)
            s.phase_ = 0;
        if (GST_EVENT_TYPE(event) == GST_EVENT_CAPS) {
            GstCaps *caps = nullptr;
            gst_event_parse_caps(event, &caps);
            auto *out = gst_caps_copy(caps);
            for (guint i = 0; i < gst_caps_get_size(out); ++i) {
                auto *structure = gst_caps_get_structure(out, i);
                gint n = 0, d = 1;
                if (gst_structure_get_fraction(structure, "framerate", &n, &d)) {
                    const guint64 divisor = std::gcd(guint64(n), guint64(s.every_));
                    const guint64 denominator = guint64(d) * (s.every_ / divisor);
                    // Native fractions use signed ints. Unrepresentable nominal
                    // rates are unknown (0/1), never a reason to lose CAPS.
                    const bool representable = denominator <= G_MAXINT;
                    gst_structure_set(structure, "framerate", GST_TYPE_FRACTION,
                                      representable ? gint(n / divisor) : 0,
                                      representable ? gint(denominator) : 1, nullptr);
                }
            }
            auto *replacement = gst_event_new_caps(out);
            gst_caps_unref(out);
            gst_event_set_seqnum(replacement, gst_event_get_seqnum(event));
            gst_event_unref(event);
            GST_PAD_PROBE_INFO_DATA(info) = replacement;
        }
        return GST_PAD_PROBE_OK;
    }
};
} // namespace camera
