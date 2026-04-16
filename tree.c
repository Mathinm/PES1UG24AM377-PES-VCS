#include "tree.h"
#include "index.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>

// ─── Mode Constants ─────────────────────────────────────────────────────────

#define MODE_FILE      0100644
#define MODE_EXEC      0100755
#define MODE_DIR       0040000

// External function declaration from object.c
extern int object_write(ObjectType type, const void *data, size_t len, ObjectID *id_out);

// ─── PROVIDED ───────────────────────────────────────────────────────────────

uint32_t get_file_mode(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return 0;

    if (S_ISDIR(st.st_mode))  return MODE_DIR;
    if (st.st_mode & S_IXUSR) return MODE_EXEC;
    return MODE_FILE;
}

int tree_parse(const void *data, size_t len, Tree *tree_out) {
    tree_out->count = 0;
    const uint8_t *ptr = (const uint8_t *)data;
    const uint8_t *end = ptr + len;

    while (ptr < end && tree_out->count < MAX_TREE_ENTRIES) {
        TreeEntry *entry = &tree_out->entries[tree_out->count];

        const uint8_t *space = memchr(ptr, ' ', end - ptr);
        if (!space) return -1; 

        char mode_str[16] = {0};
        size_t mode_len = space - ptr;
        if (mode_len >= sizeof(mode_str)) return -1;
        memcpy(mode_str, ptr, mode_len);
        entry->mode = strtol(mode_str, NULL, 8);

        ptr = space + 1; 

        const uint8_t *null_byte = memchr(ptr, '\0', end - ptr);
        if (!null_byte) return -1; 

        size_t name_len = null_byte - ptr;
        if (name_len >= sizeof(entry->name)) return -1;
        memcpy(entry->name, ptr, name_len);
        entry->name[name_len] = '\0'; 

        ptr = null_byte + 1; 

        if (ptr + HASH_SIZE > end) return -1; 
        memcpy(entry->hash.hash, ptr, HASH_SIZE);
        ptr += HASH_SIZE;

        tree_out->count++;
    }
    return 0;
}

static int compare_tree_entries(const void *a, const void *b) {
    return strcmp(((const TreeEntry *)a)->name, ((const TreeEntry *)b)->name);
}

int tree_serialize(const Tree *tree, void **data_out, size_t *len_out) {
    size_t max_size = tree->count * 296; 
    uint8_t *buffer = malloc(max_size);
    if (!buffer) return -1;

    Tree sorted_tree = *tree;
    qsort(sorted_tree.entries, sorted_tree.count, sizeof(TreeEntry), compare_tree_entries);

    size_t offset = 0;
    for (int i = 0; i < sorted_tree.count; i++) {
        const TreeEntry *entry = &sorted_tree.entries[i];
        
        int written = sprintf((char *)buffer + offset, "%o %s", entry->mode, entry->name);
        offset += written + 1; 
        
        memcpy(buffer + offset, entry->hash.hash, HASH_SIZE);
        offset += HASH_SIZE;
    }

    *data_out = buffer;
    *len_out = offset;
    return 0;
}

// ─── TODO: Implement these ──────────────────────────────────────────────────

// Recursive helper to build nested trees from index entries
static int build_tree_recursive(const IndexEntry *entries, int num_entries, const char *prefix, ObjectID *id_out) {
    Tree current_tree = { .count = 0 };
    int i = 0;
    int prefix_len = strlen(prefix);

    while (i < num_entries) {
        const char *rel_path = entries[i].path + prefix_len;
        const char *slash = strchr(rel_path, '/');

        if (!slash) {
            // It's a file at this level
            TreeEntry *te = &current_tree.entries[current_tree.count++];
            te->mode = entries[i].mode;
            strcpy(te->name, rel_path);
            te->hash = entries[i].hash;
            i++;
        } else {
            // It's a directory
            int dir_len = slash - rel_path;
            char dir_name[256];
            strncpy(dir_name, rel_path, dir_len);
            dir_name[dir_len] = '\0';

            char new_prefix[512];
            snprintf(new_prefix, sizeof(new_prefix), "%s%s/", prefix, dir_name);

            // Find all entries that fall under this directory
            int dir_entries_count = 0;
            while (i + dir_entries_count < num_entries &&
                   strncmp(entries[i + dir_entries_count].path, new_prefix, strlen(new_prefix)) == 0) {
                dir_entries_count++;
            }

            // Recursively build the subtree
            ObjectID subtree_id;
            if (build_tree_recursive(&entries[i], dir_entries_count, new_prefix, &subtree_id) != 0) {
                return -1;
            }

            // Add the subtree to our current tree
            TreeEntry *te = &current_tree.entries[current_tree.count++];
            te->mode = 0040000; // MODE_DIR
            strcpy(te->name, dir_name);
            te->hash = subtree_id;

            i += dir_entries_count;
        }
    }

    // Serialize and save this tree level
    void *tree_data = NULL;
    size_t tree_len = 0;
    if (tree_serialize(&current_tree, &tree_data, &tree_len) != 0) return -1;

    int write_res = object_write(OBJ_TREE, tree_data, tree_len, id_out);
    free(tree_data);

    return write_res;
}

int tree_from_index(ObjectID *id_out) {
    Index index;
    if (index_load(&index) != 0) return -1;
    
    if (index.count == 0) {
        // Create an empty tree if no files are staged
        Tree empty = { .count = 0 };
        void *data;
        size_t len;
        tree_serialize(&empty, &data, &len);
        int res = object_write(OBJ_TREE, data, len, id_out);
        free(data);
        return res;
    }

    return build_tree_recursive(index.entries, index.count, "", id_out);
}
// Added recursive directory traversal for nested trees
// Handles empty index edge cases safely
// Tree entries are correctly grouped by subdirectory
