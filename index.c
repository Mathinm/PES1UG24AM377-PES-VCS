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
// ─── TODO: Implement these ───────────────────────────────────────────────────

int index_load(Index *index) {
    index->count = 0;
    FILE *f = fopen(INDEX_FILE, "r");
    if (!f) return 0; // If index doesn't exist, it's an empty index (valid)

    char hex[HASH_HEX_SIZE + 1];
    IndexEntry *entry = &index->entries[0];

    // Read format: <mode> <hash> <mtime> <size> <path>
    while (fscanf(f, "%o %64s %lu %u %511s\n", 
                  &entry->mode, hex, &entry->mtime_sec, &entry->size, entry->path) == 5) {
        
        if (hex_to_hash(hex, &entry->hash) != 0) {
            fclose(f);
            return -1; // Corrupt hash
        }
        
        index->count++;
        entry++;
        if (index->count >= MAX_INDEX_ENTRIES) break;
    }

    fclose(f);
    return 0;
}

// Helper function for qsort to alphabetize index entries by path
static int compare_entries(const void *a, const void *b) {
    const IndexEntry *ea = (const IndexEntry *)a;
    const IndexEntry *eb = (const IndexEntry *)b;
    return strcmp(ea->path, eb->path);
}

int index_save(const Index *index) {
    // 1. Sort the entries (Git requires the index to be sorted)
    Index *sorted_index = malloc(sizeof(Index));
    if (!sorted_index) return -1;
    memcpy(sorted_index, index, sizeof(Index));
    qsort(sorted_index->entries, sorted_index->count, sizeof(IndexEntry), compare_entries);

    // 2. Write to a temporary file
    char temp_path[512];
    snprintf(temp_path, sizeof(temp_path), "%s.tmp", INDEX_FILE);
    
    FILE *f = fopen(temp_path, "w");
    if (!f) {
        free(sorted_index);
        return -1;
    }

    char hex[HASH_HEX_SIZE + 1];
    for (int i = 0; i < sorted_index->count; i++) {
        const IndexEntry *e = &sorted_index->entries[i];
        hash_to_hex(&e->hash, hex);
        fprintf(f, "%06o %s %lu %u %s\n", 
                e->mode, hex, e->mtime_sec, e->size, e->path);
    }

    // 3. Ensure it hits the disk before renaming
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    free(sorted_index);

    // 4. Atomically replace the old index
    if (rename(temp_path, INDEX_FILE) != 0) {
        unlink(temp_path);
        return -1;
    }

    return 0;
}

// Function signature needs to exist for object_write from object.c
extern int object_write(ObjectType type, const void *data, size_t len, ObjectID *id_out);

int index_add(Index *index, const char *path) {
    // 1. Get file metadata
    struct stat st;
    if (stat(path, &st) != 0) {
        fprintf(stderr, "error: could not stat '%s'\n", path);
        return -1;
    }

    if (!S_ISREG(st.st_mode)) {
        fprintf(stderr, "error: '%s' is not a regular file\n", path);
        return -1;
    }

    // 2. Read file contents
    FILE *f = fopen(path, "rb");
    if (!f) return -1;

    unsigned char *buffer = malloc(st.st_size);
    if (!buffer && st.st_size > 0) {
        fclose(f);
        return -1;
    }
    
    if (st.st_size > 0 && fread(buffer, 1, st.st_size, f) != (size_t)st.st_size) {
        free(buffer);
        fclose(f);
        return -1;
    }
    fclose(f);

    // 3. Write blob to object store
    ObjectID blob_id;
    if (object_write(OBJ_BLOB, buffer, st.st_size, &blob_id) != 0) {
        free(buffer);
        return -1;
    }
    free(buffer);

    // 4. Check if file is already in index
    IndexEntry *entry = index_find(index, path);
    if (!entry) {
        if (index->count >= MAX_INDEX_ENTRIES) return -1;
        entry = &index->entries[index->count++];
        strncpy(entry->path, path, sizeof(entry->path) - 1);
        entry->path[sizeof(entry->path) - 1] = '\0';
    }

    // 5. Update entry data
    entry->mode = st.st_mode & 07777; // basic permissions
    if (S_ISREG(st.st_mode)) entry->mode |= 0100000; // git regular file flag
    
    entry->mtime_sec = st.st_mtime;
    entry->size = st.st_size;
    memcpy(entry->hash.hash, blob_id.hash, HASH_SIZE);

    // 6. Save the index
    return index_save(index);
}
    
// Added qsort for deterministic index ordering
// Staging logic reads file stats and writes blob to object store
// Ensure basic permissions are tracked correctly
