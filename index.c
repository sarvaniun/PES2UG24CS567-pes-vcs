// index.c — Staging area implementation
//
// Text format of .pes/index (one entry per line, sorted by path):
//
//   <mode-octal> <64-char-hex-hash> <mtime-seconds> <size> <path>
//
// Example:
//   100644 a1b2c3d4e5f6...  1699900000 42 README.md
//   100644 f7e8d9c0b1a2...  1699900100 128 src/main.c
//
// This is intentionally a simple text format. No magic numbers, no
// binary parsing. The focus is on the staging area CONCEPT (tracking
// what will go into the next commit) and ATOMIC WRITES (temp+rename).
//
// PROVIDED functions: index_find, index_remove, index_status
// TODO functions:     index_load, index_save, index_add

#include "index.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <time.h>

extern int object_write(ObjectType type, const void *data, size_t len, ObjectID *id_out);

// ─── PROVIDED ────────────────────────────────────────────────────────────────

// Find an index entry by path (linear scan).
IndexEntry* index_find(Index *index, const char *path) {
    for (int i = 0; i < index->count; i++) {
        if (strcmp(index->entries[i].path, path) == 0)
            return &index->entries[i];
    }
    return NULL;
}

// Remove a file from the index.
// Returns 0 on success, -1 if path not in index.
int index_remove(Index *index, const char *path) {
    for (int i = 0; i < index->count; i++) {
        if (strcmp(index->entries[i].path, path) == 0) {
            int remaining = index->count - i - 1;
            if (remaining > 0)
                memmove(&index->entries[i], &index->entries[i + 1],
                        remaining * sizeof(IndexEntry));
            index->count--;
            return index_save(index);
        }
    }
    fprintf(stderr, "error: '%s' is not in the index\n", path);
    return -1;
}

// Print the status of the working directory.
//
// Identifies files that are staged, unstaged (modified/deleted in working dir),
// and untracked (present in working dir but not in index).
// Returns 0.
int index_status(const Index *index) {
    printf("Staged changes:\n");
    int staged_count = 0;
    // Note: A true Git implementation deeply diffs against the HEAD tree here. 
    // For this lab, displaying indexed files represents the staging intent.
    for (int i = 0; i < index->count; i++) {
        printf("  staged:     %s\n", index->entries[i].path);
        staged_count++;
    }
    if (staged_count == 0) printf("  (nothing to show)\n");
    printf("\n");

    printf("Unstaged changes:\n");
    int unstaged_count = 0;
    for (int i = 0; i < index->count; i++) {
        struct stat st;
        if (stat(index->entries[i].path, &st) != 0) {
            printf("  deleted:    %s\n", index->entries[i].path);
            unstaged_count++;
        } else {
            // Fast diff: check metadata instead of re-hashing file content
            if (st.st_mtime != (time_t)index->entries[i].mtime_sec || st.st_size != (off_t)index->entries[i].size) {
                printf("  modified:   %s\n", index->entries[i].path);
                unstaged_count++;
            }
        }
    }
    if (unstaged_count == 0) printf("  (nothing to show)\n");
    printf("\n");

    printf("Untracked files:\n");
    int untracked_count = 0;
    DIR *dir = opendir(".");
    if (dir) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            // Skip hidden directories, parent directories, and build artifacts
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
            if (strcmp(ent->d_name, ".pes") == 0) continue;
            if (strcmp(ent->d_name, "pes") == 0) continue; // compiled executable
            if (strstr(ent->d_name, ".o") != NULL) continue; // object files

            // Check if file is tracked in the index
            int is_tracked = 0;
            for (int i = 0; i < index->count; i++) {
                if (strcmp(index->entries[i].path, ent->d_name) == 0) {
                    is_tracked = 1; 
                    break;
                }
            }
            
            if (!is_tracked) {
                struct stat st;
                stat(ent->d_name, &st);
                if (S_ISREG(st.st_mode)) { // Only list regular files for simplicity
                    printf("  untracked:  %s\n", ent->d_name);
                    untracked_count++;
                }
            }
        }
        closedir(dir);
    }
    if (untracked_count == 0) printf("  (nothing to show)\n");
    printf("\n");

    return 0;
}

// ─── TODO: Implement these ───────────────────────────────────────────────────

// Load the index from .pes/index.
//
// HINTS - Useful functions:
//   - fopen (with "r"), fscanf, fclose : reading the text file line by line
//   - hex_to_hash                      : converting the parsed string to ObjectID
//
// Returns 0 on success, -1 on error.
int index_load(Index *index) {
    index->entries = NULL;
    index->count = 0;
    index->capacity = 0;

    FILE *f = fopen(INDEX_FILE, "r");
    if (!f) {
        // If file doesn't exist, it's not an error; just start with empty index.
        return (errno == ENOENT) ? 0 : -1;
    }

    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        // Remove trailing newline
        line[strcspn(line, "\n")] = '\0';
        if (line[0] == '\0') continue;

        IndexEntry entry;
        char hash_hex[HASH_HEX_SIZE + 1];
        int n = 0;
        // Format: <mode-octal> <hash-hex> <mtime-seconds> <size> <path>
        if (sscanf(line, "%o %64s %ld %ld %n", &entry.mode, hash_hex,
                   &entry.mtime_sec, &entry.size, &n) != 4) {
            continue; // skip malformed lines
        }
        if (hex_to_hash(hash_hex, &entry.hash) != 0) continue;

        // The rest of the line after the last parsed field is the path
        entry.path = strdup(line + n);
        if (!entry.path) {
            fclose(f);
            return -1;
        }

        // Expand array if needed
        if (index->count >= index->capacity) {
            size_t new_cap = index->capacity ? index->capacity * 2 : 16;
            IndexEntry *new_entries = realloc(index->entries, new_cap * sizeof(IndexEntry));
            if (!new_entries) {
                free(entry.path);
                fclose(f);
                return -1;
            }
            index->entries = new_entries;
            index->capacity = new_cap;
        }
        index->entries[index->count++] = entry;
    }
    fclose(f);
    return 0;
}

// Save the index to .pes/index atomically.
//
// HINTS - Useful functions and syscalls:
//   - qsort                            : sorting the entries array by path
//   - fopen (with "w"), fprintf        : writing to the temporary file
//   - hash_to_hex                      : converting ObjectID for text output
//   - fflush, fileno, fsync, fclose    : flushing userspace buffers and syncing to disk
//   - rename                           : atomically moving the temp file over the old index
//
// Returns 0 on success, -1 on error.
static int cmp_index_by_path_save(const void *a, const void *b) {
    const IndexEntry *ea = (const IndexEntry *)a;
    const IndexEntry *eb = (const IndexEntry *)b;
    return strcmp(ea->path, eb->path);
}

int index_save(const Index *index) {
    // Create a sorted copy
    IndexEntry *sorted = malloc(index->count * sizeof(IndexEntry));
    if (!sorted) return -1;
    memcpy(sorted, index->entries, index->count * sizeof(IndexEntry));
    qsort(sorted, index->count, sizeof(IndexEntry), cmp_index_by_path_save);

    // Write to temporary file
    char temp_path[512];
    snprintf(temp_path, sizeof(temp_path), "%s.temp.XXXXXX", INDEX_FILE);
    int fd = mkstemp(temp_path);
    if (fd < 0) {
        free(sorted);
        return -1;
    }
    FILE *f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        unlink(temp_path);
        free(sorted);
        return -1;
    }

    for (int i = 0; i < index->count; i++) {
        IndexEntry *e = &sorted[i];
        char hex[HASH_HEX_SIZE + 1];
        hash_to_hex(&e->hash, hex);
        fprintf(f, "%06o %s %ld %ld %s\n",
                e->mode, hex, (long)e->mtime_sec, (long)e->size, e->path);
    }

    fflush(f);
    if (fsync(fileno(f)) != 0) {
        fclose(f);
        unlink(temp_path);
        free(sorted);
        return -1;
    }
    fclose(f);

    if (rename(temp_path, INDEX_FILE) != 0) {
        unlink(temp_path);
        free(sorted);
        return -1;
    }

    free(sorted);
    return 0;
}

// Stage a file for the next commit.
//
// HINTS - Useful functions and syscalls:
//   - fopen, fread, fclose             : reading the target file's contents
//   - object_write                     : saving the contents as OBJ_BLOB
//   - stat / lstat                     : getting file metadata (size, mtime, mode)
//   - index_find                       : checking if the file is already staged
//
// Returns 0 on success, -1 on error.
int index_add(Index *index, const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return -1;

    FILE *f = fopen(path, "rb");
    if (!f) return -1;

    char *content = malloc(st.st_size);
    if (!content) {
        fclose(f);
        return -1;
    }
    if (fread(content, 1, st.st_size, f) != (size_t)st.st_size) {
        free(content);
        fclose(f);
        return -1;
    }
    fclose(f);

    ObjectID blob_id;
    if (object_write(OBJ_BLOB, content, st.st_size, &blob_id) != 0) {
        free(content);
        return -1;
    }
    free(content);

    // Determine mode: 100644 regular, 100755 executable
    mode_t mode = (st.st_mode & S_IXUSR) ? 0100755 : 0100644;

    IndexEntry *existing = index_find(index, path);
    if (existing) {
        existing->mode = mode;
        existing->hash = blob_id;
        existing->mtime_sec = st.st_mtime;
        existing->size = st.st_size;
    } else {
        // Expand capacity if needed
        if (index->count >= index->capacity) {
            size_t new_cap = index->capacity ? index->capacity * 2 : 16;
            IndexEntry *new_entries = realloc(index->entries, new_cap * sizeof(IndexEntry));
            if (!new_entries) return -1;
            index->entries = new_entries;
            index->capacity = new_cap;
        }
        IndexEntry *entry = &index->entries[index->count++];
        entry->mode = mode;
        entry->hash = blob_id;
        entry->mtime_sec = st.st_mtime;
        entry->size = st.st_size;
        entry->path = strdup(path);
        if (!entry->path) return -1;
    }

    return index_save(index);
}