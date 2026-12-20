#ifndef ASUCKLESS_ACLIP_H
#define ASUCKLESS_ACLIP_H

#include <stddef.h>
#include <stdint.h>

#define ACLIP_DEFAULT_MAX_ITEMS 64
#define ACLIP_DEFAULT_MAX_BYTES (64 * 1024 * 1024) /* 64 MiB total RAM cap */
#define ACLIP_MAX_ITEM_BYTES (32 * 1024 * 1024) /* 32 MiB single item cap */
#define ACLIP_INCR_TIMEOUT_MS 5000

/* Shared IPC client helpers (binary-safe length-prefixed clip.sock) */
int clip_ipc_put(const char* mime, const uint8_t* data, size_t len, uint64_t* out_id);
int clip_ipc_get(uint64_t id, char* out_mime, size_t mime_cap, uint8_t** out_data, size_t* out_len);

/* Subcommands */
int clip_daemon_run(int argc, char** argv);
int clip_cli_run(int argc, char** argv);
int clip_shot_run(int argc, char** argv);
int clip_pin_run(int argc, char** argv);

/* Pure in-memory 24-bit RGB (3 bytes/pixel) <-> PNG helpers */
int clip_png_encode_rgb(const uint8_t* rgb, int w, int h, uint8_t** out_png, size_t* out_len);
int clip_png_decode_rgb(const uint8_t* png, size_t len, uint8_t** out_rgb, int* out_w, int* out_h);

#endif
