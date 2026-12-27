/* C interface of the Rust core library (pc/core). Keep in sync with src/lib.rs. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A UTF-8 string owned by the Rust library. Release it with wcam_str_free. */
typedef struct WcamStr {
    uint8_t* ptr;
    size_t len;
} WcamStr;

/* Version of the core library (static, do not free). */
const char* wcam_core_version(void);

/* Releases a string returned by the library. Safe to call with a null pointer. */
void wcam_str_free(WcamStr s);

/* Optional in-app panel, restricted to the local loopback interface. The UI
   thread owns the handle and serves exactly one reply per successful read. */
typedef struct WcamPanel WcamPanel;
WcamPanel* wcam_panel_start(const uint8_t key[64], uint16_t* port, void (*wake)(uint32_t), uint32_t thread_id);
/* read returns 0 for no work, 1 for an input/snapshot and 2 for a stream frame.
   The frame buffer belongs to the current request until send is called. */
int32_t wcam_panel_read(WcamPanel* panel, WcamStr* out);
uint8_t* wcam_panel_buffer(WcamPanel* panel, size_t size);
void wcam_panel_send(WcamPanel* panel, const uint8_t* meta, size_t meta_len, const uint8_t* jpeg, size_t len);
void wcam_panel_stop(WcamPanel* panel);

/* Reads a teleprompter script from a .txt or .docx file. path is UTF-8 (path_len bytes, no
   terminator needed). Returns 0 and the text in *out, or non-zero and a Chinese error message
   in *out. Either way release *out with wcam_str_free. */
int32_t wcam_read_script(const uint8_t* path, size_t path_len, WcamStr* out);

/* ---- The core: phone connection and microphone ------------------------------------------- */

typedef struct WcamCore WcamCore;

/* Called from a core thread when events are waiting. Call wcam_core_next_event on your own
   thread until it returns 0. */
typedef void (*WcamWakeFn)(void* user);

/* Called on the network thread for every preview frame: H.264 Annex-B access unit, phone
   BOOTTIME in microseconds, capture time on the PC clock (0 until the clocks are synchronized),
   flags bit 0 = keyframe. data is only valid during the call. */
typedef void (*WcamVideoFn)(void* user, const uint8_t* data, size_t len, int64_t pts_us, int64_t capture_pc_ns,
                            uint32_t flags);

/* data_dir (UTF-8, may be null) holds state.json (paired phones, chosen microphone). */
WcamCore* wcam_core_start(const uint8_t* data_dir, size_t data_dir_len, void* user, WcamWakeFn wake,
                          WcamVideoFn video);
/* Stops all threads; no callbacks are made after it returns. */
void wcam_core_stop(WcamCore* core);
/* Commands (UTF-8 JSON): {"cmd":"discover"}, {"cmd":"connect","ip":"...","pin":"..."},
   {"cmd":"disconnect"}, {"cmd":"send","msg":{...}}, {"cmd":"forget","ip":"..."},
   {"cmd":"micDevice","id":"..."} (empty = Windows default), {"cmd":"micRefresh"}. */
void wcam_core_command(WcamCore* core, const uint8_t* json, size_t len);
/* Next event (UTF-8 JSON) into *out: returns 1 (free *out with wcam_str_free) or 0 if none. */
int32_t wcam_core_next_event(WcamCore* core, WcamStr* out);
/* Microphone levels in dBFS: peak L, peak R, RMS L, RMS R. */
void wcam_core_mic_levels(WcamCore* core, float* out4);
/* The PC clock (performance counter) in nanoseconds. */
int64_t wcam_now_ns(void);

/* More commands (step 4):
   {"cmd":"recordAudio","id":"...","path":"x.wav"}  record the microphone (and x.wav.json: timing)
   {"cmd":"stopAudio","id":"..."}                   -> event {"type":"audioRecorded",...}
   {"cmd":"download","file":"VID_x.mp4","dest":"..."} -> events {"type":"download","state":
                                                       "progress"|"done"|"failed",...}
   {"cmd":"deleteFile","file":"..."}                -> event {"type":"deleted","ok":...}
   {"cmd":"listFiles"}                              -> event {"type":"phoneFiles","files":[...]} */

/* ---- Lining up the PC recording with the phone's video ----------------------------------- */

typedef struct WcamEnvelope WcamEnvelope;
/* Loudness envelope of a mono signal at `rate`: 2000 values a second. */
WcamEnvelope* wcam_env_new(uint32_t rate);
/* Feeds n samples, writes up to cap values to out, returns how many. */
size_t wcam_env_push(WcamEnvelope* env, const float* samples, size_t n, float* out, size_t cap);
void wcam_env_free(WcamEnvelope* env);

/* params (JSON): {"wav","t0MonoNs","clock":[[atNs,offsetNs,rttNs],...],"phoneStartS","fallbackT0PcNs",
   "learnedLagMs"}; learnedLagMs: what the sound said about the clock model in earlier takes, applied
   first (so quiet takes get it too). phone_env: envelope of the phone's sound track. Result JSON in
   *out (free it): {"ok","a","b","rate","frames","method","windows","used","lagMs","learnedMs",
   "clockBased","driftPpm","residualMs","message"} where recording frame = a + b * video seconds;
   method: clock | sound+clock | sound | start | sound+start; lagMs is against the bare clock model.
   Returns 0 when it worked. */
int32_t wcam_align(const uint8_t* params, size_t len, const float* phone_env, size_t env_len, WcamStr* out);

typedef struct WcamRender WcamRender;
/* The recording on the video's timeline: output frame n = recording frame a + b*n/out_rate.
   Silence where the recording has nothing. Null on failure. */
WcamRender* wcam_render_open(const uint8_t* path, size_t len, double a, double b, uint32_t out_rate,
                             uint64_t out_frames, uint32_t* channels);
/* Interleaved frames into out; returns how many (0 at the end). */
size_t wcam_render_read(WcamRender* r, float* out, size_t frames);
void wcam_render_close(WcamRender* r);

/* H.264 helpers for the export (h264.rs). NAL units without start code or length prefix.
   ids: an SPS/PPS/slice's ids, -1 where it has none; cabac: a PPS's entropy_coding_mode_flag.
   renumber: an SPS gets sps_id, a PPS pps_id (and refers to sps_id), a slice refers to pps_id
   (CAVLC slices only); result bytes in *out (free with wcam_str_free).
   avcc_with: an avcC record with one more SPS and PPS. All return 0, or -1 on bad input. */
int32_t wcam_h264_ids(const uint8_t* nal, size_t len, int32_t* sps, int32_t* pps, int32_t* cabac);
int32_t wcam_h264_renumber(const uint8_t* nal, size_t len, uint32_t sps_id, uint32_t pps_id, WcamStr* out);
int32_t wcam_avcc_with(const uint8_t* avcc, size_t len, const uint8_t* sps, size_t sps_len, const uint8_t* pps,
                       size_t pps_len, WcamStr* out);

#ifdef __cplusplus
}
#endif
