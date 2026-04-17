// object.c — Content-addressable object store
//
// Every piece of data (file contents, directory listings, commits) is stored
// as an "object" named by its SHA-256 hash. Objects are stored under
// .pes/objects/XX/YYYYYY... where XX is the first two hex characters of the
// hash (directory sharding).
//
// PROVIDED functions: compute_hash, object_path, object_exists, hash_to_hex, hex_to_hash
// TODO functions:     object_write, object_read

#include "pes.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <openssl/evp.h>
#include <errno.h>

// ─── PROVIDED ────────────────────────────────────────────────────────────────

void hash_to_hex(const ObjectID *id, char *hex_out) {
    for (int i = 0; i < HASH_SIZE; i++) {
        sprintf(hex_out + i * 2, "%02x", id->hash[i]);
    }
    hex_out[HASH_HEX_SIZE] = '\0';
}

int hex_to_hash(const char *hex, ObjectID *id_out) {
    if (strlen(hex) < HASH_HEX_SIZE) return -1;
    for (int i = 0; i < HASH_SIZE; i++) {
        unsigned int byte;
        if (sscanf(hex + i * 2, "%2x", &byte) != 1) return -1;
        id_out->hash[i] = (uint8_t)byte;
    }
    return 0;
}

void compute_hash(const void *data, size_t len, ObjectID *id_out) {
    unsigned int hash_len;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    EVP_DigestInit_ex(ctx, EVP_sha256(), NULL);
    EVP_DigestUpdate(ctx, data, len);
    EVP_DigestFinal_ex(ctx, id_out->hash, &hash_len);
    EVP_MD_CTX_free(ctx);
}

// Get the filesystem path where an object should be stored.
// Format: .pes/objects/XX/YYYYYYYY...
// The first 2 hex chars form the shard directory; the rest is the filename.
void object_path(const ObjectID *id, char *path_out, size_t path_size) {
    char hex[HASH_HEX_SIZE + 1];
    hash_to_hex(id, hex);
    snprintf(path_out, path_size, "%s/%.2s/%s", OBJECTS_DIR, hex, hex + 2);
}

int object_exists(const ObjectID *id) {
    char path[512];
    object_path(id, path, sizeof(path));
    return access(path, F_OK) == 0;
}

// ─── TODO: Implement these ──────────────────────────────────────────────────

// Write an object to the store.
//
// Object format on disk:
//   "<type> <size>\0<data>"
//   where <type> is "blob", "tree", or "commit"
//   and <size> is the decimal string of the data length
//
// Steps:
//   1. Build the full object: header ("blob 16\0") + data
//   2. Compute SHA-256 hash of the FULL object (header + data)
//   3. Check if object already exists (deduplication) — if so, just return success
//   4. Create shard directory (.pes/objects/XX/) if it doesn't exist
//   5. Write to a temporary file in the same shard directory
//   6. fsync() the temporary file to ensure data reaches disk
//   7. rename() the temp file to the final path (atomic on POSIX)
//   8. Open and fsync() the shard directory to persist the rename
//   9. Store the computed hash in *id_out

// HINTS - Useful syscalls and functions for this phase:
//   - sprintf / snprintf : formatting the header string
//   - compute_hash       : hashing the combined header + data
//   - object_exists      : checking for deduplication
//   - mkdir              : creating the shard directory (use mode 0755)
//   - open, write, close : creating and writing to the temp file
//                          (Use O_CREAT | O_WRONLY | O_TRUNC, mode 0644)
//   - fsync              : flushing the file descriptor to disk
//   - rename             : atomically moving the temp file to the final path
//

//
// Returns 0 on success, -1 on error.
int object_write(ObjectType type, const void *data, size_t len, ObjectID *id_out) {
    const char *type_str;
    switch (type) {
        case OBJ_BLOB:   type_str = "blob";   break;
        case OBJ_TREE:   type_str = "tree";   break;
        case OBJ_COMMIT: type_str = "commit"; break;
        default: return -1;
    }
    
    char header[64];
    int header_len = snprintf(header, sizeof(header), "%s %zu", type_str, len);
    size_t total_size = header_len + 1 + len;
    unsigned char *full_object = malloc(total_size);
    if (!full_object) return -1;
    
    memcpy(full_object, header, header_len);
    full_object[header_len] = '\0';
    memcpy(full_object + header_len + 1, data, len);
    
    compute_hash(full_object, total_size, id_out);
    
    // === NEW CODE STARTS HERE ===
    if (object_exists(id_out)) {
        free(full_object);
        return 0;
    }
    
    char path[512];
    object_path(id_out, path, sizeof(path));
    
    char dir_path[512];
    snprintf(dir_path, sizeof(dir_path), "%s/%02x", OBJECTS_DIR, id_out->hash[0]);
    if (mkdir(dir_path, 0755) != 0 && errno != EEXIST) {
        free(full_object);
        return -1;
    }
    
    char temp_path[512];
    snprintf(temp_path, sizeof(temp_path), "%s.temp.XXXXXX", path);
    int temp_fd = mkstemp(temp_path);
    if (temp_fd < 0) {
        free(full_object);
        return -1;
    }
    
    ssize_t written = write(temp_fd, full_object, total_size);
    if (written != (ssize_t)total_size) {
        close(temp_fd);
        unlink(temp_path);
        free(full_object);
        return -1;
    }
    
    // For now, close and return success (fsync and rename later)
        // ... after write ...
    // 6. fsync the temp file
    if (fsync(temp_fd) != 0) {
        close(temp_fd);
        unlink(temp_path);
        free(full_object);
        return -1;
    }
    close(temp_fd);
    free(full_object);
    
    // 7. Atomic rename
    if (rename(temp_path, path) != 0) {
        unlink(temp_path);
        return -1;
    }
    
    // 8. fsync the shard directory
    int dir_fd = open(dir_path, O_RDONLY | O_DIRECTORY);
    if (dir_fd >= 0) {
        fsync(dir_fd);
        close(dir_fd);
    }
    
    return 0;
}

// Read an object from the store.
//
// Steps:
//   1. Build the file path from the hash using object_path()
//   2. Open and read the entire file
//   3. Parse the header to extract the type string and size
//   4. Verify integrity: recompute the SHA-256 of the file contents
//      and compare to the expected hash (from *id). Return -1 if mismatch.
//   5. Set *type_out to the parsed ObjectType
//   6. Allocate a buffer, copy the data portion (after the \0), set *data_out and *len_out
//
// HINTS - Useful syscalls and functions for this phase:
//   - object_path        : getting the target file path
//   - fopen, fread, fseek: reading the file into memory
//   - memchr             : safely finding the '\0' separating header and data
//   - strncmp            : parsing the type string ("blob", "tree", "commit")
//   - compute_hash       : re-hashing the read data for integrity verification
//   - memcmp             : comparing the computed hash against the requested hash
//   - malloc, memcpy     : allocating and returning the extracted data
//
// The caller is responsible for calling free(*data_out).
// Returns 0 on success, -1 on error (file not found, corrupt, etc.).
int object_read(const ObjectID *id, ObjectType *type_out, void **data_out, size_t *len_out) {
    // 1. Build path
    char path[512];
    object_path(id, path, sizeof(path));
    
    // 2. Open and read entire file
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    
    fseek(f, 0, SEEK_END);
    long file_size = ftell(f);
    rewind(f);
    
    unsigned char *file_content = malloc(file_size);
    if (!file_content) {
        fclose(f);
        return -1;
    }
    if (fread(file_content, 1, file_size, f) != (size_t)file_size) {
        free(file_content);
        fclose(f);
        return -1;
    }
    fclose(f);
    
    // 3. Parse header
    unsigned char *null_pos = memchr(file_content, '\0', file_size);
    if (!null_pos) {
        free(file_content);
        return -1;
    }
    
    // Header string before null
    char header[128];
    size_t header_len = null_pos - file_content;
    if (header_len >= sizeof(header)) {
        free(file_content);
        return -1;
    }
    memcpy(header, file_content, header_len);
    header[header_len] = '\0';
    
    // Parse type and size
    char type_str[16];
    size_t declared_size;
    if (sscanf(header, "%15s %zu", type_str, &declared_size) != 2) {
        free(file_content);
        return -1;
    }
    
    ObjectType type;
    if (strcmp(type_str, "blob") == 0) type = OBJ_BLOB;
    else if (strcmp(type_str, "tree") == 0) type = OBJ_TREE;
    else if (strcmp(type_str, "commit") == 0) type = OBJ_COMMIT;
    else {
        free(file_content);
        return -1;
    }
    
    free(file_content);
    return -1;

        // 4. Verify integrity: recompute hash of file content
    ObjectID computed_id;
    compute_hash(file_content, file_size, &computed_id);
    if (memcmp(computed_id.hash, id->hash, HASH_SIZE) != 0) {
        free(file_content);
        return -1;
    }
    
    // 5. Extract data portion
    size_t data_len = file_size - (header_len + 1);
    if (data_len != declared_size) {
        free(file_content);
        return -1;
    }
    
    void *data = malloc(data_len);
    if (!data) {
        free(file_content);
        return -1;
    }
    memcpy(data, null_pos + 1, data_len);
    
    *type_out = type;
    *data_out = data;
    *len_out = data_len;
    
    free(file_content);
    return 0;
}