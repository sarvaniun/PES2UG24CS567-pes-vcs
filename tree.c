// tree.c — Tree object serialization and construction
//
// PROVIDED functions: get_file_mode, tree_parse, tree_serialize
// TODO functions:     tree_from_index
//
// Binary tree format (per entry, concatenated with no separators):
//   "<mode-as-ascii-octal> <name>\0<32-byte-binary-hash>"
//
// Example single entry (conceptual):
//   "100644 hello.txt\0" followed by 32 raw bytes of SHA-256

#include "tree.h"
#include "index.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include "pes.h"

// Forward declarations for object functions (implemented in object.c)
extern int object_write(ObjectType type, const void *data, size_t len, ObjectID *id_out);
extern int object_read(const ObjectID *id, ObjectType *type_out, void **data_out, size_t *len_out);
// ─── Mode Constants ─────────────────────────────────────────────────────────

#define MODE_FILE      0100644
#define MODE_EXEC      0100755
#define MODE_DIR       0040000

// ─── PROVIDED ───────────────────────────────────────────────────────────────

// Determine the object mode for a filesystem path.
uint32_t get_file_mode(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return 0;

    if (S_ISDIR(st.st_mode))  return MODE_DIR;
    if (st.st_mode & S_IXUSR) return MODE_EXEC;
    return MODE_FILE;
}

// Parse binary tree data into a Tree struct safely.
// Returns 0 on success, -1 on parse error.
int tree_parse(const void *data, size_t len, Tree *tree_out) {
    tree_out->count = 0;
    const uint8_t *ptr = (const uint8_t *)data;
    const uint8_t *end = ptr + len;

    while (ptr < end && tree_out->count < MAX_TREE_ENTRIES) {
        TreeEntry *entry = &tree_out->entries[tree_out->count];

        // 1. Safely find the space character for the mode
        const uint8_t *space = memchr(ptr, ' ', end - ptr);
        if (!space) return -1; // Malformed data

        // Parse mode into an isolated buffer
        char mode_str[16] = {0};
        size_t mode_len = space - ptr;
        if (mode_len >= sizeof(mode_str)) return -1;
        memcpy(mode_str, ptr, mode_len);
        entry->mode = strtol(mode_str, NULL, 8);

        ptr = space + 1; // Skip space

        // 2. Safely find the null terminator for the name
        const uint8_t *null_byte = memchr(ptr, '\0', end - ptr);
        if (!null_byte) return -1; // Malformed data

        size_t name_len = null_byte - ptr;
        if (name_len >= sizeof(entry->name)) return -1;
        memcpy(entry->name, ptr, name_len);
        entry->name[name_len] = '\0'; // Ensure null-terminated

        ptr = null_byte + 1; // Skip null byte

        // 3. Read the 32-byte binary hash
        if (ptr + HASH_SIZE > end) return -1; 
        memcpy(entry->hash.hash, ptr, HASH_SIZE);
        ptr += HASH_SIZE;

        tree_out->count++;
    }
    return 0;
}

// Helper for qsort to ensure consistent tree hashing
static int compare_tree_entries(const void *a, const void *b) {
    return strcmp(((const TreeEntry *)a)->name, ((const TreeEntry *)b)->name);
}

// Serialize a Tree struct into binary format for storage.
// Caller must free(*data_out).
// Returns 0 on success, -1 on error.
int tree_serialize(const Tree *tree, void **data_out, size_t *len_out) {
    // Estimate max size: (6 bytes mode + 1 byte space + 256 bytes name + 1 byte null + 32 bytes hash) per entry
    size_t max_size = tree->count * 296; 
    uint8_t *buffer = malloc(max_size);
    if (!buffer) return -1;

    // Create a mutable copy to sort entries (Git requirement)
    Tree sorted_tree = *tree;
    qsort(sorted_tree.entries, sorted_tree.count, sizeof(TreeEntry), compare_tree_entries);

    size_t offset = 0;
    for (int i = 0; i < sorted_tree.count; i++) {
        const TreeEntry *entry = &sorted_tree.entries[i];
        
        // Write mode and name (%o writes octal correctly for Git standards)
        int written = sprintf((char *)buffer + offset, "%o %s", entry->mode, entry->name);
        offset += written + 1; // +1 to step over the null terminator written by sprintf
        
        // Write binary hash
        memcpy(buffer + offset, entry->hash.hash, HASH_SIZE);
        offset += HASH_SIZE;
    }

    *data_out = buffer;
    *len_out = offset;
    return 0;
}

// ─── TODO: Implement these ──────────────────────────────────────────────────

// Build a tree hierarchy from the current index and write all tree
// objects to the object store.
//
// HINTS - Useful functions and concepts for this phase:
//   - index_load      : load the staged files into memory
//   - strchr          : find the first '/' in a path to separate directories from files
//   - strncmp         : compare prefixes to group files belonging to the same subdirectory
//   - Recursion       : you will likely want to create a recursive helper function 
//                       (e.g., `write_tree_level(entries, count, depth)`) to handle nested dirs.
//   - tree_serialize  : convert your populated Tree struct into a binary buffer
//   - object_write    : save that binary buffer to the store as OBJ_TREE
//
// Returns 0 on success, -1 on error.
// Forward declaration
// Recursively build a tree from a slice of index entries (already sorted by path)
// Recursively build a tree from a slice of index entries (already sorted by path)
static int write_tree_recursive(IndexEntry *entries, int count, ObjectID *out_id) {
    Tree tree;
    tree.count = 0;

    int i = 0;
    while (i < count) {
        char *path = entries[i].path;
        char *slash = strchr(path, '/');

        if (slash == NULL) {
            // This is a file in the current directory
            if (tree.count >= MAX_TREE_ENTRIES) return -1;
            TreeEntry *entry = &tree.entries[tree.count++];
            entry->mode = entries[i].mode;
            strncpy(entry->name, path, sizeof(entry->name) - 1);
            entry->name[sizeof(entry->name) - 1] = '\0';
            memcpy(&entry->hash, &entries[i].hash, HASH_SIZE);
            i++;
        } else {
            // This is a directory; collect all entries under this directory
            size_t dir_len = slash - path;
            char dir_name[256];
            if (dir_len >= sizeof(dir_name)) return -1;
            memcpy(dir_name, path, dir_len);
            dir_name[dir_len] = '\0';

            // Find all entries that start with "dirname/"
            int j = i;
            while (j < count &&
                   strncmp(entries[j].path, dir_name, dir_len) == 0 &&
                   entries[j].path[dir_len] == '/') {
                j++;
            }

            // Create a sub-array of entries with the directory prefix stripped
            int sub_count = j - i;
            IndexEntry *sub_entries = malloc(sub_count * sizeof(IndexEntry));
            if (!sub_entries) return -1;

            for (int k = 0; k < sub_count; k++) {
                // Copy the whole entry
                sub_entries[k] = entries[i + k];
                // Adjust the path to be relative (skip "dirname/")
                // Since path is a fixed array, we must copy the substring
                const char *old_path = entries[i + k].path;
                const char *relative_path = old_path + dir_len + 1; // skip "dirname/"
                strncpy(sub_entries[k].path, relative_path, sizeof(sub_entries[k].path) - 1);
                sub_entries[k].path[sizeof(sub_entries[k].path) - 1] = '\0';
            }

            // Recursively build the subtree
            ObjectID subtree_id;
            int ret = write_tree_recursive(sub_entries, sub_count, &subtree_id);
            free(sub_entries);
            if (ret != 0) return -1;

            // Add the directory entry to the current tree
            if (tree.count >= MAX_TREE_ENTRIES) return -1;
            TreeEntry *entry = &tree.entries[tree.count++];
            entry->mode = MODE_DIR;
            strncpy(entry->name, dir_name, sizeof(entry->name) - 1);
            entry->name[sizeof(entry->name) - 1] = '\0';
            memcpy(&entry->hash, &subtree_id, HASH_SIZE);

            i = j;
        }
    }

    // Serialize and write the tree object
    void *data;
    size_t len;
    if (tree_serialize(&tree, &data, &len) != 0) return -1;
    int ret = object_write(OBJ_TREE, data, len, out_id);
    free(data);
    return ret;
}

static int cmp_index_by_path(const void *a, const void *b) {
    const IndexEntry *ea = (const IndexEntry *)a;
    const IndexEntry *eb = (const IndexEntry *)b;
    return strcmp(ea->path, eb->path);
}

int tree_from_index(ObjectID *id_out) {
    Index idx;
    if (index_load(&idx) != 0) {
        return -1;
    }

    if (idx.count == 0) {
        Tree empty_tree = { .count = 0 };
        void *data;
        size_t len;
        if (tree_serialize(&empty_tree, &data, &len) != 0) {
            return -1;
        }
        int ret = object_write(OBJ_TREE, data, len, id_out);
        free(data);
        return ret;
    }

    qsort(idx.entries, idx.count, sizeof(IndexEntry), cmp_index_by_path);

    int ret = write_tree_recursive(idx.entries, idx.count, id_out);
    // No cleanup needed; index uses static arrays
    return ret;
}