#include "pes.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <openssl/evp.h>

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

int object_write(ObjectType type, const void *data, size_t len, ObjectID *id_out) {
    // 1. Map enum to string
    const char *type_str;
    if (type == OBJ_BLOB) type_str = "blob";
    else if (type == OBJ_TREE) type_str = "tree";
    else if (type == OBJ_COMMIT) type_str = "commit";
    else return -1;

    // 2. Format header
    char header[64];
    int header_len = snprintf(header, sizeof(header), "%s %zu", type_str, len);
    
    // 3. Combine header + \0 + data
    size_t total_len = header_len + 1 + len;
    unsigned char *buffer = malloc(total_len);
    if (!buffer) return -1;
    
    memcpy(buffer, header, header_len);
    buffer[header_len] = '\0';
    memcpy(buffer + header_len + 1, data, len);

    // 4. Compute hash and populate id_out
    compute_hash(buffer, total_len, id_out);

    // 5. Deduplication check
    if (object_exists(id_out)) {
        free(buffer);
        return 0;
    }

    // 6. Create paths
    char hex[HASH_HEX_SIZE + 1];
    hash_to_hex(id_out, hex);
    
    char dir_path[512];
    snprintf(dir_path, sizeof(dir_path), "%s/%.2s", OBJECTS_DIR, hex);
    mkdir(dir_path, 0755);

    char file_path[512];
    object_path(id_out, file_path, sizeof(file_path));

    // 7. Write to file
    int fd = open(file_path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0) {
        free(buffer);
        return -1;
    }
    write(fd, buffer, total_len);
    fsync(fd);
    close(fd);

    free(buffer);
    return 0;
}

int object_read(const ObjectID *id, ObjectType *type_out, void **data_out, size_t *len_out) {
    char path[512];
    object_path(id, path, sizeof(path));

    FILE *f = fopen(path, "rb");
    if (!f) return -1;

    fseek(f, 0, SEEK_END);
    long total_size = ftell(f);
    fseek(f, 0, SEEK_SET);

    unsigned char *buffer = malloc(total_size);
    if (!buffer) {
        fclose(f);
        return -1;
    }

    if (fread(buffer, 1, total_size, f) != (size_t)total_size) {
        free(buffer);
        fclose(f);
        return -1;
    }
    fclose(f);

    // Integrity check
    ObjectID computed_id;
    compute_hash(buffer, total_size, &computed_id);
    if (memcmp(id->hash, computed_id.hash, HASH_SIZE) != 0) {
        free(buffer);
        return -1;
    }

    // Parse header
    char *null_byte = memchr(buffer, '\0', total_size);
    if (!null_byte) {
        free(buffer);
        return -1;
    }

    size_t header_len = null_byte - (char *)buffer;
    *len_out = total_size - header_len - 1;

    char type_str[16];
    sscanf((char *)buffer, "%15s", type_str);

    if (strcmp(type_str, "blob") == 0) *type_out = OBJ_BLOB;
    else if (strcmp(type_str, "tree") == 0) *type_out = OBJ_TREE;
    else if (strcmp(type_str, "commit") == 0) *type_out = OBJ_COMMIT;
    else {
        free(buffer);
        return -1;
    }

    *data_out = malloc(*len_out);
    if (!*data_out) {
        free(buffer);
        return -1;
    }
    memcpy(*data_out, buffer + header_len + 1, *len_out);

    free(buffer);
    return 0;
}
// Added SHA256 integrity checks
// Directory sharding enabled
// Deduplication handled via object_exists
