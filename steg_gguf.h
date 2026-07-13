/*
 * Create a minimal Qwen3-architecture GGUF file with steganography space.
 *
 * The model uses tiny dimensions (n_embd=2, n_head=1, n_layer=1, n_vocab=2)
 * to minimize overhead. The three FFN tensors (ffn_gate, ffn_up, ffn_down)
 * are sized via n_ff to provide a large contiguous region for steg data.
 *
 * Library API:
 *   int gguf_create_steg(size_t steg_size_bytes, int fd,
 *                        uint64_t *out_steg_offset, uint64_t *out_steg_size);
 *   Returns 0 on success, -1 on error.
 *   The fd must be open for writing and is owned by the caller.
 *
 *   int gguf_read_steg(int fd,
 *                      uint64_t *out_steg_offset, uint64_t *out_steg_size);
 *   Returns 0 on success, -1 on error.
 *   Parses an existing GGUF file to recover the steganography region
 *   offset and size. The fd must be open for reading and is owned by
 *   the caller.
 *
 * Usage example (compile: cc -o create_steg_gguf create_steg_gguf.c):
 *
 *   #include <fcntl.h>
 *   #include <unistd.h>
 *   int main(int argc, char **argv) {
 *       size_t steg = argc > 1 ? atol(argv[1]) : 1048576;
 *       const char *path = argc > 2 ? argv[2] : "/dev/shm/dummy_qwen3.gguf";
 *       int fd = open(path, O_CREAT | O_RDWR | O_TRUNC, 0644);
 *       if (fd < 0) return 1;
 *       uint64_t off, sz;
 *       if (gguf_create_steg(steg, fd, &off, &sz) != 0) { close(fd); return 1; }
 *       close(fd);
 *       fprintf(stderr, "steg: offset=%lu size=%lu\n",
 *               (unsigned long)off, (unsigned long)sz);
 *       return 0;
 *   }
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>

#define N_EMBD 2
#define N_HEAD 1
#define N_HEAD_KV 1
#define N_LAYER 1
#define N_VOCAB 2
#define ALIGN 32
#define GGUF_VERSION 3

#define GGUF_TYPE_UINT32 4
#define GGUF_TYPE_INT32 5
#define GGUF_TYPE_FLOAT32 6
#define GGUF_TYPE_STRING 8
#define GGUF_TYPE_ARRAY 9

#define GGML_TYPE_F32 0

#define N_EMBD_HEAD_K (N_EMBD / N_HEAD)
#define N_EMBD_Q (N_EMBD_HEAD_K * N_HEAD)
#define N_EMBD_KV (N_EMBD_HEAD_K * N_HEAD_KV)
#define N_EMBD_QKV (N_EMBD_Q + N_EMBD_KV + N_EMBD_KV)

#define F32_SIZE 4

/* ---- growable byte buffer ---- */

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} buf_t;

static int buf_reserve(buf_t *b, size_t extra) {
    if (b->len + extra <= b->cap) return 0;
    size_t ncap = b->cap ? b->cap : 256;
    while (ncap < b->len + extra) ncap *= 2;
    uint8_t *nd = (uint8_t *)realloc(b->data, ncap);
    if (!nd) return -1;
    b->data = nd;
    b->cap = ncap;
    return 0;
}

static int buf_write(buf_t *b, const void *src, size_t n) {
    if (buf_reserve(b, n) != 0) return -1;
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return 0;
}

static int buf_u32(buf_t *b, uint32_t v) {
    return buf_write(b, &v, 4);
}

static int buf_i32(buf_t *b, int32_t v) {
    return buf_write(b, &v, 4);
}

static int buf_u64(buf_t *b, uint64_t v) {
    return buf_write(b, &v, 8);
}

static int buf_f32(buf_t *b, float v) {
    return buf_write(b, &v, 4);
}

static int buf_str(buf_t *b, const char *s) {
    uint64_t len = strlen(s);
    if (buf_u64(b, len) != 0) return -1;
    return buf_write(b, s, (size_t)len);
}

/* ---- write_all helper ---- */

static int write_all(int fd, const void *buf, size_t n) {
    const char *p = (const char *)buf;
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

/* ---- KV pair writers ---- */

static int kv_string(buf_t *b, const char *key, const char *val) {
    if (buf_str(b, key) != 0) return -1;
    if (buf_i32(b, GGUF_TYPE_STRING) != 0) return -1;
    return buf_str(b, val);
}

static int kv_uint32(buf_t *b, const char *key, uint32_t val) {
    if (buf_str(b, key) != 0) return -1;
    if (buf_i32(b, GGUF_TYPE_UINT32) != 0) return -1;
    return buf_u32(b, val);
}

static int kv_float32(buf_t *b, const char *key, float val) {
    if (buf_str(b, key) != 0) return -1;
    if (buf_i32(b, GGUF_TYPE_FLOAT32) != 0) return -1;
    return buf_f32(b, val);
}

static int kv_array_string(buf_t *b, const char *key, const char *const *vals, int count) {
    if (buf_str(b, key) != 0) return -1;
    if (buf_i32(b, GGUF_TYPE_ARRAY) != 0) return -1;
    if (buf_i32(b, GGUF_TYPE_STRING) != 0) return -1;
    if (buf_u64(b, (uint64_t)count) != 0) return -1;
    for (int i = 0; i < count; i++) {
        if (buf_str(b, vals[i]) != 0) return -1;
    }
    return 0;
}

static int kv_array_float32(buf_t *b, const char *key, const float *vals, int count) {
    if (buf_str(b, key) != 0) return -1;
    if (buf_i32(b, GGUF_TYPE_ARRAY) != 0) return -1;
    if (buf_i32(b, GGUF_TYPE_FLOAT32) != 0) return -1;
    if (buf_u64(b, (uint64_t)count) != 0) return -1;
    for (int i = 0; i < count; i++) {
        if (buf_f32(b, vals[i]) != 0) return -1;
    }
    return 0;
}

static int kv_array_int32(buf_t *b, const char *key, const int32_t *vals, int count) {
    if (buf_str(b, key) != 0) return -1;
    if (buf_i32(b, GGUF_TYPE_ARRAY) != 0) return -1;
    if (buf_i32(b, GGUF_TYPE_INT32) != 0) return -1;
    if (buf_u64(b, (uint64_t)count) != 0) return -1;
    for (int i = 0; i < count; i++) {
        if (buf_i32(b, vals[i]) != 0) return -1;
    }
    return 0;
}

/* ---- tensor info writer ---- */

static int tensor_info(buf_t *b, const char *name, const int64_t *dims, int n_dims, int32_t dtype,
                       uint64_t offset) {
    if (buf_str(b, name) != 0) return -1;
    if (buf_u32(b, (uint32_t)n_dims) != 0) return -1;
    for (int i = 0; i < n_dims; i++) {
        if (buf_u64(b, (uint64_t)dims[i]) != 0) return -1;
    }
    if (buf_i32(b, dtype) != 0) return -1;
    return buf_u64(b, offset);
}

/* ---- pad helper ---- */

static size_t pad_up(size_t x, size_t n) {
    return ((x + n - 1) / n) * n;
}

/* ---- tensor table ---- */

typedef struct {
    const char *name;
    int n_dims;
    int64_t dims[2];
    size_t nbytes;
    int is_norm; /* fill with 1.0f instead of zeros */
} tensor_def_t;

static void build_tensor_table(tensor_def_t *t, int64_t n_ff) {
    /* n_dims=2 dims are stored as {ne[0], ne[1]} in GGUF */
    static const tensor_def_t tmpl[11] = {
        {"token_embd.weight", 2, {N_EMBD, N_VOCAB}, N_EMBD * N_VOCAB * F32_SIZE, 0},
        {"output_norm.weight", 1, {N_EMBD, 0}, N_EMBD * F32_SIZE, 1},
        {"blk.0.attn_norm.weight", 1, {N_EMBD, 0}, N_EMBD * F32_SIZE, 1},
        {"blk.0.attn_q_norm.weight", 1, {N_EMBD_HEAD_K, 0}, N_EMBD_HEAD_K * F32_SIZE, 1},
        {"blk.0.attn_k_norm.weight", 1, {N_EMBD_HEAD_K, 0}, N_EMBD_HEAD_K * F32_SIZE, 1},
        {"blk.0.attn_qkv.weight", 2, {N_EMBD, N_EMBD_QKV}, N_EMBD * N_EMBD_QKV * F32_SIZE, 0},
        {"blk.0.attn_output.weight", 2, {N_EMBD_Q, N_EMBD}, N_EMBD_Q * N_EMBD * F32_SIZE, 0},
        {"blk.0.ffn_norm.weight", 1, {N_EMBD, 0}, N_EMBD * F32_SIZE, 1},
        {NULL, 0, {0, 0}, 0, 0}, /* ffn_gate - filled below */
        {NULL, 0, {0, 0}, 0, 0}, /* ffn_up   - filled below */
        {NULL, 0, {0, 0}, 0, 0}, /* ffn_down - filled below */
    };
    memcpy(t, tmpl, sizeof(tmpl));

    t[8].name = "blk.0.ffn_gate.weight";
    t[8].n_dims = 2;
    t[8].dims[0] = N_EMBD;
    t[8].dims[1] = n_ff;
    t[8].nbytes = N_EMBD * (size_t)n_ff * F32_SIZE;
    t[8].is_norm = 0;

    t[9].name = "blk.0.ffn_up.weight";
    t[9].n_dims = 2;
    t[9].dims[0] = N_EMBD;
    t[9].dims[1] = n_ff;
    t[9].nbytes = N_EMBD * (size_t)n_ff * F32_SIZE;
    t[9].is_norm = 0;

    t[10].name = "blk.0.ffn_down.weight";
    t[10].n_dims = 2;
    t[10].dims[0] = n_ff;
    t[10].dims[1] = N_EMBD;
    t[10].nbytes = N_EMBD * (size_t)n_ff * F32_SIZE;
    t[10].is_norm = 0;
}

/* ---- main library function ---- */

int gguf_create_steg(size_t steg_size, int fd, uint64_t *out_steg_offset, uint64_t *out_steg_size) {
    /* compute n_ff: smallest multiple of 4 so that 24*n_ff >= steg_size */
    int64_t n_ff = (int64_t)((steg_size + 23) / 24);
    n_ff = ((n_ff + 3) / 4) * 4;
    size_t actual_steg = (size_t)24 * (size_t)n_ff;

#ifdef DEBUG
    fprintf(stderr, "Configuration:\n");
    fprintf(stderr, "  n_embd=%d n_head=%d n_head_kv=%d n_layer=%d\n", N_EMBD, N_HEAD, N_HEAD_KV,
            N_LAYER);
    fprintf(stderr, "  n_vocab=%d n_ff=%lld\n", N_VOCAB, (long long)n_ff);
    fprintf(stderr, "  Requested steg: %zu bytes (%.1f MB)\n", steg_size,
            (double)steg_size / 1048576.0);
    fprintf(stderr, "  Actual steg:    %zu bytes (%.1f MB)\n", actual_steg,
            (double)actual_steg / 1048576.0);
    fprintf(stderr, "  fd: %d\n", fd);
#endif

    /* build tensor table */
    tensor_def_t tensors[11];
    build_tensor_table(tensors, n_ff);

    /* compute tensor offsets within the data section */
    size_t offsets[11];
    size_t cur = 0;
    for (int i = 0; i < 11; i++) {
        offsets[i] = cur;
        cur += pad_up(tensors[i].nbytes, ALIGN);
    }
    size_t steg_rel = offsets[8];
#ifdef DEBUG
    size_t total_data = cur;
#endif

    /* build metadata buffer */
    buf_t b = {0};
    int kv_count = 20;

    /* header */
    buf_write(&b, "GGUF", 4);
    buf_u32(&b, GGUF_VERSION);
    buf_u64(&b, 11); /* tensor count */
    buf_u64(&b, (uint64_t)kv_count);

    /* KV pairs */
    kv_string(&b, "general.architecture", "qwen3");
    kv_string(&b, "general.name", "model-qwen3-arch");
    kv_uint32(&b, "general.quantization_version", 0);
    kv_uint32(&b, "general.file_type", 0);
    kv_uint32(&b, "general.alignment", ALIGN);
    kv_uint32(&b, "qwen3.context_length", 32);
    kv_uint32(&b, "qwen3.embedding_length", N_EMBD);
    kv_uint32(&b, "qwen3.block_count", N_LAYER);
    kv_uint32(&b, "qwen3.attention.head_count", N_HEAD);
    kv_uint32(&b, "qwen3.attention.head_count_kv", N_HEAD_KV);
    kv_uint32(&b, "qwen3.feed_forward_length", (uint32_t)n_ff);
    kv_float32(&b, "qwen3.attention.layer_norm_rms_epsilon", 1e-6f);
    kv_float32(&b, "qwen3.rope.freq_base", 10000.0f);
    kv_string(&b, "tokenizer.ggml.model", "gpt2");

    const char *tokens[] = {"<pad>", "<unk>"};
    kv_array_string(&b, "tokenizer.ggml.tokens", tokens, 2);
    kv_array_string(&b, "tokenizer.ggml.merges", NULL, 0);
    float scores[] = {0.0f, 0.0f};
    kv_array_float32(&b, "tokenizer.ggml.scores", scores, 2);
    int32_t token_types[] = {1, 1};
    kv_array_int32(&b, "tokenizer.ggml.token_type", token_types, 2);

    kv_uint32(&b, "tokenizer.ggml.bos_token_id", 0);
    kv_uint32(&b, "tokenizer.ggml.eos_token_id", 1);

    /* tensor info */
    for (int i = 0; i < 11; i++) {
        tensor_info(&b, tensors[i].name, tensors[i].dims, tensors[i].n_dims, GGML_TYPE_F32,
                    (uint64_t)offsets[i]);
    }

    size_t meta_len = b.len;
    size_t data_start = pad_up(meta_len, ALIGN);
    size_t meta_padding = data_start - meta_len;

    uint64_t steg_abs = (uint64_t)data_start + (uint64_t)steg_rel;
#ifdef DEBUG
    uint64_t file_size = (uint64_t)data_start + (uint64_t)total_data;
#endif

#ifdef DEBUG
    fprintf(stderr, "\nLayout:\n");
    fprintf(stderr, "  Metadata: %zu bytes + %zu padding = %zu\n", meta_len, meta_padding,
            data_start);
    fprintf(stderr, "  Small tensors: %zu bytes (padded)\n", steg_rel);
    fprintf(stderr, "  Steg offset:   %llu (0x%llx)\n", (unsigned long long)steg_abs,
            (unsigned long long)steg_abs);
    fprintf(stderr, "  Steg size:     %zu bytes\n", actual_steg);
    fprintf(stderr, "  Total file:    %llu bytes (%.1f MB)\n", (unsigned long long)file_size,
            (double)file_size / 1048576.0);
#endif

    /* reset fd to empty state */
    if (ftruncate(fd, 0) < 0) {
        fprintf(stderr, "Error: ftruncate failed: %s\n", strerror(errno));
        free(b.data);
        return -1;
    }
    if (lseek(fd, 0, SEEK_SET) < 0) {
        fprintf(stderr, "Error: lseek failed: %s\n", strerror(errno));
        free(b.data);
        return -1;
    }

    static uint8_t zeros[ALIGN];

    /* metadata */
    if (write_all(fd, b.data, meta_len) < 0) {
        fprintf(stderr, "Error: write metadata failed: %s\n", strerror(errno));
        free(b.data);
        return -1;
    }
    /* metadata padding */
    if (meta_padding > 0 && write_all(fd, zeros, meta_padding) < 0) {
        fprintf(stderr, "Error: write metadata padding failed: %s\n", strerror(errno));
        free(b.data);
        return -1;
    }

    /* tensor data */
    size_t chunk_sz = 1 << 20; /* 1 MB zero chunk */
    uint8_t *chunk = (uint8_t *)malloc(chunk_sz);
    if (!chunk) {
        fprintf(stderr, "Error: out of memory\n");
        free(b.data);
        return -1;
    }
    memset(chunk, 0, chunk_sz);

    for (int i = 0; i < 11; i++) {
        size_t sz = tensors[i].nbytes;
        if (tensors[i].is_norm) {
            /* fill with 1.0f */
            size_t n_elem = sz / F32_SIZE;
            float one = 1.0f;
            for (size_t j = 0; j < n_elem; j++) {
                if (write_all(fd, &one, F32_SIZE) < 0) {
                    fprintf(stderr, "Error: write norm tensor failed: %s\n", strerror(errno));
                    free(chunk);
                    free(b.data);
                    return -1;
                }
            }
        } else {
            /* fill with zeros */
            size_t remaining = sz;
            while (remaining > 0) {
                size_t w = remaining < chunk_sz ? remaining : chunk_sz;
                if (write_all(fd, chunk, w) < 0) {
                    fprintf(stderr, "Error: write zero tensor failed: %s\n", strerror(errno));
                    free(chunk);
                    free(b.data);
                    return -1;
                }
                remaining -= w;
            }
        }
        /* inter-tensor padding */
        size_t p = pad_up(sz, ALIGN) - sz;
        if (p > 0 && write_all(fd, zeros, p) < 0) {
            fprintf(stderr, "Error: write inter-tensor padding failed: %s\n", strerror(errno));
            free(chunk);
            free(b.data);
            return -1;
        }
    }

    free(chunk);
    free(b.data);

#ifdef DEBUG
    /* verify file size */
    struct stat st;
    if (fstat(fd, &st) < 0) {
        fprintf(stderr, "Warning: cannot stat fd to verify size\n");
    } else {
        fprintf(stderr, "\nWritten: fd=%d\n", fd);
        fprintf(stderr, "  File size: %lld bytes (%.1f MB)\n", (long long)st.st_size,
                (double)st.st_size / 1048576.0);
        if ((uint64_t)st.st_size != file_size) {
            fprintf(stderr, "  WARNING: expected %llu, got %lld\n", (unsigned long long)file_size,
                    (long long)st.st_size);
        } else {
            fprintf(stderr, "  OK\n");
        }
    }
#endif

#ifdef DEBUG
    fprintf(stderr, "\nSteganography region:\n");
    fprintf(stderr, "  file offset: %llu\n", (unsigned long long)steg_abs);
    fprintf(stderr, "  size: %zu bytes (%.1f MB)\n", actual_steg, (double)actual_steg / 1048576.0);
    fprintf(stderr, "  tensors: ffn_gate.weight + ffn_up.weight + ffn_down.weight\n");
#endif

    if (out_steg_offset) *out_steg_offset = steg_abs;
    if (out_steg_size) *out_steg_size = actual_steg;
    return 0;
}

/* ---- read helpers for parsing existing GGUF files ---- */

static int pread_all(int fd, void *buf, size_t n, uint64_t offset) {
    char *p = (char *)buf;
    while (n > 0) {
        ssize_t r = pread(fd, p, n, (off_t)offset);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        p += r;
        n -= (size_t)r;
        offset += (uint64_t)r;
    }
    return 0;
}

static int gguf_skip_value(int fd, uint64_t *cur, int32_t type) {
    switch (type) {
    case 0:
    case 1:
    case 7: /* UINT8, INT8, BOOL */
        *cur += 1;
        return 0;
    case 2:
    case 3: /* UINT16, INT16 */
        *cur += 2;
        return 0;
    case 4:
    case 5:
    case 6: /* UINT32, INT32, FLOAT32 */
        *cur += 4;
        return 0;
    case 10:
    case 11:
    case 12: /* UINT64, INT64, FLOAT64 */
        *cur += 8;
        return 0;
    case 8: { /* STRING */
        uint64_t len;
        if (pread_all(fd, &len, 8, *cur) < 0) return -1;
        *cur += 8 + len;
        return 0;
    }
    case 9: { /* ARRAY */
        int32_t elem_type;
        if (pread_all(fd, &elem_type, 4, *cur) < 0) return -1;
        *cur += 4;
        uint64_t count;
        if (pread_all(fd, &count, 8, *cur) < 0) return -1;
        *cur += 8;
        for (uint64_t i = 0; i < count; i++) {
            if (gguf_skip_value(fd, cur, elem_type) < 0) return -1;
        }
        return 0;
    }
    default:
        return -1;
    }
}

int gguf_read_steg(int fd, uint64_t *out_steg_offset, uint64_t *out_steg_size) {
    uint64_t cur = 0;

    /* header */
    char magic[4];
    if (pread_all(fd, magic, 4, cur) < 0) {
        fprintf(stderr, "gguf_read_steg: failed to read magic\n");
        return -1;
    }
    cur += 4;
    if (memcmp(magic, "GGUF", 4) != 0) {
        fprintf(stderr, "gguf_read_steg: bad magic\n");
        return -1;
    }

    uint32_t version;
    if (pread_all(fd, &version, 4, cur) < 0) return -1;
    cur += 4;
    if (version != GGUF_VERSION) {
        fprintf(stderr, "gguf_read_steg: unsupported version %u\n", version);
        return -1;
    }

    uint64_t tensor_count, kv_count;
    if (pread_all(fd, &tensor_count, 8, cur) < 0) return -1;
    cur += 8;
    if (pread_all(fd, &kv_count, 8, cur) < 0) return -1;
    cur += 8;

    /* parse KV pairs */
    uint32_t n_ff = 0;
    uint32_t alignment = ALIGN;
    int found_n_ff = 0;

    for (uint64_t i = 0; i < kv_count; i++) {
        uint64_t key_len;
        if (pread_all(fd, &key_len, 8, cur) < 0) return -1;
        cur += 8;

        char key[256];
        if (key_len >= sizeof(key)) {
            fprintf(stderr, "gguf_read_steg: key too long (%llu)\n", (unsigned long long)key_len);
            return -1;
        }
        if (pread_all(fd, key, (size_t)key_len, cur) < 0) return -1;
        cur += key_len;
        key[key_len] = '\0';

        int32_t type;
        if (pread_all(fd, &type, 4, cur) < 0) return -1;
        cur += 4;

        if (strcmp(key, "qwen3.feed_forward_length") == 0 && type == GGUF_TYPE_UINT32) {
            if (pread_all(fd, &n_ff, 4, cur) < 0) return -1;
            cur += 4;
            found_n_ff = 1;
        } else if (strcmp(key, "general.alignment") == 0 && type == GGUF_TYPE_UINT32) {
            if (pread_all(fd, &alignment, 4, cur) < 0) return -1;
            cur += 4;
        } else {
            if (gguf_skip_value(fd, &cur, type) < 0) {
                fprintf(stderr, "gguf_read_steg: failed to skip value for key '%s'\n", key);
                return -1;
            }
        }
    }

    if (!found_n_ff || n_ff == 0) {
        fprintf(stderr, "gguf_read_steg: qwen3.feed_forward_length not found or invalid\n");
        return -1;
    }
    if (alignment == 0) alignment = ALIGN;

    /* parse tensor infos */
    uint64_t ffn_gate_offset = 0;
    int found_ffn_gate = 0;

    for (uint64_t i = 0; i < tensor_count; i++) {
        uint64_t name_len;
        if (pread_all(fd, &name_len, 8, cur) < 0) return -1;
        cur += 8;

        char name[256];
        if (name_len >= sizeof(name)) {
            fprintf(stderr, "gguf_read_steg: tensor name too long (%llu)\n",
                    (unsigned long long)name_len);
            return -1;
        }
        if (pread_all(fd, name, (size_t)name_len, cur) < 0) return -1;
        cur += name_len;
        name[name_len] = '\0';

        uint32_t n_dims;
        if (pread_all(fd, &n_dims, 4, cur) < 0) return -1;
        cur += 4;

        cur += (uint64_t)n_dims * 8; /* skip dims */

        int32_t dtype;
        if (pread_all(fd, &dtype, 4, cur) < 0) return -1;
        cur += 4;

        uint64_t tensor_off;
        if (pread_all(fd, &tensor_off, 8, cur) < 0) return -1;
        cur += 8;

        if (strcmp(name, "blk.0.ffn_gate.weight") == 0) {
            ffn_gate_offset = tensor_off;
            found_ffn_gate = 1;
        }
    }

    if (!found_ffn_gate) {
        fprintf(stderr, "gguf_read_steg: blk.0.ffn_gate.weight tensor not found\n");
        return -1;
    }

    /* data section starts after metadata, aligned */
    uint64_t data_start = ((cur + alignment - 1) / alignment) * alignment;
    uint64_t steg_abs = data_start + ffn_gate_offset;
    uint64_t actual_steg = (uint64_t)24 * (uint64_t)n_ff;

    /* sanity check: steg region must fit within the file */
    struct stat st;
    if (fstat(fd, &st) == 0) {
        if (steg_abs + actual_steg > (uint64_t)st.st_size) {
            fprintf(stderr, "gguf_read_steg: steg region (%llu + %llu) exceeds file size (%lld)\n",
                    (unsigned long long)steg_abs, (unsigned long long)actual_steg,
                    (long long)st.st_size);
            return -1;
        }
    }

    if (out_steg_offset) *out_steg_offset = steg_abs;
    if (out_steg_size) *out_steg_size = actual_steg;
    return 0;
}
