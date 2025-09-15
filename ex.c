#include <math.h>
#include <unistd.h>

extern "C" {
#include <spa/param/audio/format-utils.h>
#include <pipewire/pipewire.h>
}

#define M_PI_M2 ( M_PI + M_PI )

#define DEFAULT_RATE            48000
#define DEFAULT_CHANNELS        2
#define DEFAULT_VOLUME          1.0
#define TONE_FREQUENCY          1000
#define TONE_DURATION_MS        100

struct pipewire_setup {
        struct pw_main_loop *loop;
        struct pw_stream *stream;
        struct spa_source *timer;
        double accumulator;
        int playing;
        int initialized;
        int should_exit;
};

static void on_timer_timeout(void *userdata, uint64_t expirations)
{
        struct pipewire_setup *setup = static_cast<struct pipewire_setup*>(userdata);
        
        setup->playing = 0;
        setup->should_exit = 1;
        pw_stream_set_active(setup->stream, 0);
        pw_main_loop_quit(setup->loop);
        
        if (setup->timer) {
                pw_loop_destroy_source(pw_main_loop_get_loop(setup->loop), setup->timer);
                setup->timer = NULL;
        }
}

static void on_process(void *userdata)
{
        struct pipewire_setup *setup = static_cast<struct pipewire_setup*>(userdata);
        struct pw_buffer *b;
        struct spa_buffer *buf;
        int i, c, n_frames, stride;
        int16_t *dst, val;

        if (!setup->playing) {
                return;
        }

        if ((b = pw_stream_dequeue_buffer(setup->stream)) == NULL) {
                pw_log_warn("out of buffers: %m");
                return;
        }

        buf = b->buffer;
        if ((dst = static_cast<int16_t*>(buf->datas[0].data)) == NULL) {
                pw_stream_queue_buffer(setup->stream, b);
                return;
        }

        stride = sizeof(int16_t) * DEFAULT_CHANNELS;
        n_frames = buf->datas[0].maxsize / stride;
        if (b->requested)
                n_frames = SPA_MIN(b->requested, n_frames);

        for (i = 0; i < n_frames; i++) {
                setup->accumulator += M_PI_M2 * TONE_FREQUENCY / DEFAULT_RATE;
                if (setup->accumulator >= M_PI_M2)
                        setup->accumulator -= M_PI_M2;

                val = sin(setup->accumulator) * DEFAULT_VOLUME * 32767.0;
                for (c = 0; c < DEFAULT_CHANNELS; c++)
                        *dst++ = val;
        }

        buf->datas[0].chunk->offset = 0;
        buf->datas[0].chunk->stride = stride;
        buf->datas[0].chunk->size = n_frames * stride;

        pw_stream_queue_buffer(setup->stream, b);
}

static const struct pw_stream_events stream_events = {
        PW_VERSION_STREAM_EVENTS,
        .process = on_process,
};

int pipewire_init(struct pipewire_setup *setup)
{
        const struct spa_pod *params[1];
        uint8_t buffer[1024];
        struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
        struct spa_audio_info_raw audio_info = SPA_AUDIO_INFO_RAW_INIT(
                .format = SPA_AUDIO_FORMAT_S16,
                .rate = DEFAULT_RATE,
                .channels = DEFAULT_CHANNELS
        );

        if (setup->initialized) {
        }

        setup->loop = NULL;
        setup->stream = NULL;
        setup->timer = NULL;
        setup->accumulator = 0.0;
        setup->playing = 0;
        setup->should_exit = 0;

        setup->loop = pw_main_loop_new(NULL);
        if (!setup->loop) {
                pw_log_error("Failed to create main loop");
                return -1;
        }

        setup->stream = pw_stream_new_simple(
                        pw_main_loop_get_loop(setup->loop),
                        "transient-tone",
                        pw_properties_new(
                                PW_KEY_MEDIA_TYPE, "Audio",
                                PW_KEY_MEDIA_CATEGORY, "Playback",
                                PW_KEY_MEDIA_ROLE, "Music",
                                NULL),
                        &stream_events,
                        setup);

        if (!setup->stream) {
                pw_log_error("Failed to create stream");
                pw_main_loop_destroy(setup->loop);
                return -1;
        }

        params[0] = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &audio_info);

        if (pw_stream_connect(setup->stream,
                              PW_DIRECTION_OUTPUT,
                              PW_ID_ANY,
                              static_cast<pw_stream_flags>(
                                      PW_STREAM_FLAG_AUTOCONNECT |
                                      PW_STREAM_FLAG_MAP_BUFFERS |
                                      PW_STREAM_FLAG_RT_PROCESS),
                              params, 1) < 0) {
                pw_log_error("Failed to connect stream");
                pw_stream_destroy(setup->stream);
                pw_main_loop_destroy(setup->loop);
                return -1;
        }

        setup->initialized = 1;
        return 0;
}

void pipewire_cleanup(struct pipewire_setup *setup)
{
        if (!setup->initialized) {
                return;
        }

        if (setup->timer) {
                pw_loop_destroy_source(pw_main_loop_get_loop(setup->loop), setup->timer);
                setup->timer = NULL;
        }

        if (setup->stream) {
                pw_stream_destroy(setup->stream);
                setup->stream = NULL;
        }

        if (setup->loop) {
                pw_main_loop_destroy(setup->loop);
                setup->loop = NULL;
        }

        setup->initialized = 0;
}

int play_tone(struct pipewire_setup *setup)
{
        struct timespec timeout_value;

        if (!setup->initialized) {
                pw_log_error("PipeWire not initialized");
                return -1;
        }

        if (setup->timer) {
                pw_loop_destroy_source(pw_main_loop_get_loop(setup->loop), setup->timer);
                setup->timer = NULL;
        }

        setup->timer = pw_loop_add_timer(pw_main_loop_get_loop(setup->loop),
                                        on_timer_timeout, setup);
        if (!setup->timer) {
                pw_log_error("Failed to create timer");
                return -1;
        }

        timeout_value.tv_sec = 0;
        timeout_value.tv_nsec = TONE_DURATION_MS * 1000000L; /* 100ms in nanoseconds */
        
        pw_loop_update_timer(pw_main_loop_get_loop(setup->loop), setup->timer, 
                            &timeout_value, NULL, 0);

        setup->accumulator = 0.0;
        setup->playing = 1;
        setup->should_exit = 0;
        pw_stream_set_active(setup->stream, 1);

        pw_main_loop_run(setup->loop);

        return 0;
}

int main(int argc, char *argv[])
{
        struct pipewire_setup setup = { 0 };

        pw_init(&argc, &argv);

        if (pipewire_init(&setup) < 0) {
                pw_log_error("Failed to initialize PipeWire");
                pw_deinit();
                return -1;
        }

                
				play_tone(&setup);
        pipewire_cleanup(&setup);
        pw_deinit();

        return 0;
}
