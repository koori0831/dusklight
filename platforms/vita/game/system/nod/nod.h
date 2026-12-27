#pragma once
/**
 * The part of the disc library "nod" that Aurora's DVD layer uses, for plain GameCube images (.iso,
 * .gcm). The desktop build links the real library, which is written in Rust and also reads
 * compressed and Wii images.
 */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NodHandle NodHandle;

typedef enum NodResult {
    NOD_RESULT_OK,
    NOD_RESULT_ERR,
} NodResult;

typedef enum NodNodeKind {
    NOD_NODE_KIND_FILE,
    NOD_NODE_KIND_DIRECTORY,
} NodNodeKind;

typedef enum NodPartitionKind {
    NOD_PARTITION_KIND_DATA,
} NodPartitionKind;

typedef struct NodDiscStream {
    void* user_data;
    int64_t (*read_at)(void* user_data, uint64_t offset, void* out, size_t len);
    int64_t (*stream_len)(void* user_data);
    void (*close)(void* user_data);
} NodDiscStream;

typedef struct NodDiscOptions {
    size_t preloader_threads;
} NodDiscOptions;

typedef struct NodDiscHeader {
    char game_id[6];
    uint8_t disc_num;
    uint8_t disc_version;
    uint8_t audio_streaming;
    uint8_t audio_stream_buf_size;
} NodDiscHeader;

typedef struct NodData {
    const uint8_t* data;
    size_t size;
} NodData;

typedef struct NodPartitionMeta {
    NodData raw_dol;
} NodPartitionMeta;

/** Returns the index of the entry to visit next. For a directory, size is the index after its last entry. */
typedef uint32_t (*NodFstCallback)(uint32_t index, NodNodeKind kind, const char* name, uint32_t size, void* user_data);

NodResult nod_disc_open_stream(const NodDiscStream* stream, const NodDiscOptions* options, NodHandle** out);
NodResult nod_disc_open_partition_kind(NodHandle* disc, NodPartitionKind kind, const void* options, NodHandle** out);
NodResult nod_disc_header(const NodHandle* disc, NodDiscHeader* out);
NodResult nod_partition_meta(NodHandle* partition, NodPartitionMeta* out);
NodResult nod_partition_open_file(NodHandle* partition, uint32_t index, NodHandle** out);
void nod_partition_iterate_fst(NodHandle* partition, NodFstCallback callback, void* user_data);
int64_t nod_read(NodHandle* handle, void* out, size_t len);
int64_t nod_seek(NodHandle* handle, int64_t offset, int32_t whence);
void nod_free(NodHandle* handle);

#ifdef __cplusplus
}
#endif
