#include <iostream>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <unistd.h>
#include <filesystem>
#include <functional>
#include <cstring>
#include <cassert>
#include <optional>

size_t init_keys_cap = 2;
size_t init_vals_cap = 4; // bytes

void ensure_dir(std::string_view dir_path) {
    if (std::filesystem::create_directories(dir_path)) {
        std::printf("INFO: dir created: %s\n", dir_path.data());
    }
}

int ensure_file(std::string_view file_path) {
    int fd = open(file_path.data(), O_RDWR | O_CREAT, 0644);
    if (fd == -1) {
        throw std::system_error(errno, std::generic_category(), "ensure file");
    }

    return fd;
}

size_t get_file_size(int fd) {
    struct stat st{};
    if (fstat(fd, &st) == -1) {
        throw std::system_error(errno, std::generic_category(), "get_file_size");
    }

    return st.st_size;
}

size_t ensure_file_size(int fd, size_t expected_size) {
    size_t actual_size = get_file_size(fd);
    if (actual_size < expected_size) {
        if (ftruncate(fd, expected_size) == -1) {
            throw std::system_error(errno, std::generic_category(), "ensure_file_size");
        }
        actual_size = expected_size;
    }
    return actual_size;
}

struct Header {
    size_t keys_cap;
    size_t keys_size;

    size_t vals_cap;
    size_t vals_size;
};

enum class KeyStatus {
    Unused,
    Used,
    // Deleted,
};

struct Key {
    KeyStatus status;
    size_t hash;
    size_t key_off;
    size_t val_off;
};

class FileHeader {
private:
    int fd;
    Header* h;
public:
    FileHeader(const std::string& dir) {
        std::string file_path = dir + "/header.bin";
        fd = ensure_file(file_path);

        size_t header_size = ensure_file_size(fd, sizeof(Header));
        void* data = mmap(NULL, header_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) {
            throw std::system_error(errno, std::generic_category(), "mmap header");
        }

        h = static_cast<Header*>(data);
        std::printf("Header: keys cap: %ld\n", h->keys_cap );
        std::printf("Header: keys size: %ld\n", h->keys_size );
        std::printf("Header: values cap: %ld\n", h->vals_cap);
        std::printf("Header: values size: %ld\n", h->vals_size);
    }

    size_t keys_cap() {
        return h->keys_cap;
    }

    size_t keys_size() {
        return h->keys_size;
    }

    void set_keys_cap(size_t cap) {
        h->keys_cap = cap;
    }

    void inc_keys() {
        ++h->keys_size;
    }

    size_t vals_cap() {
        return h->vals_cap;
    }

    size_t vals_size() {
        return h->vals_size;
    }

    void set_vals_cap(size_t cap) {
        h->vals_cap = cap;
    }

    void inc_vals_size_by(size_t size) {
        h->vals_size += size;
    }
};

class FileKeys {
private:
    FileHeader& h;
    int fd;
    Key* keys;

    size_t get_hash(std::string_view key) {
        return std::hash<std::string_view>{}(key);
    }

    size_t get_index(std::string_view key) {
        return get_hash(key) % h.keys_cap();
    }

    Key get_key_at(size_t index) {
        return *(keys + index);
    }

    size_t get_unused_index(size_t hash) {
        assert(h.keys_size() < h.keys_cap());
        size_t index = hash % h.keys_cap();
        do {
            Key* k = (Key*)(keys + index);
            if (k->status == KeyStatus::Unused) {
                return index;
            }
            index = (index + 1) % h.keys_cap(); // linear probing
        } while(true);
    }
public:
    FileKeys(const std::string dir, FileHeader& _h) : h(_h) {
        std::string file_path = dir + "/keys.bin";
        fd = ensure_file(file_path);
        if (h.keys_cap() < init_keys_cap) {
            ensure_file_size(fd, sizeof(Key) * init_keys_cap);

            h.set_keys_cap(init_keys_cap);
            std::printf("INFO: Init keys capacity: %ld\n", init_keys_cap);
        }

        void* data = mmap(NULL, h.keys_cap() * sizeof(Key), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) {
            throw std::system_error(errno, std::generic_category(), "mmap keys");
        }
        keys = static_cast<Key*>(data);
    }

    void add(std::string_view key, size_t key_off, size_t val_off) {
        assert(h.keys_size() < h.keys_cap());

        size_t hash = get_hash(key);

        size_t index = get_unused_index(hash);
        // std::printf("INFO: Add key %s at index: %ld, keys cap %ld\n", key.c_str(), index, h.keys_cap());
        auto k = Key{KeyStatus::Used, hash, key_off, val_off};

        std::memcpy(keys + index, &k, sizeof(Key));
        h.inc_keys();
    }

    void update_key_at(size_t index, size_t val_off) {
        Key* old_key = keys + index;
        auto k = Key{KeyStatus::Used, old_key->hash, old_key->key_off, val_off};
        std::memcpy(keys + index, &k, sizeof(Key));
    }

    std::optional<Key> get(std::string_view key) {
        size_t hash = get_hash(key);

        size_t index = hash % h.keys_cap();
        Key k = get_key_at(index++);

        while(k.hash != hash) {
            if (k.status != KeyStatus::Used) {
                return std::nullopt;
            }
            k = get_key_at(index++);
        }
        return k;
    }

    std::optional<Key> get(std::string_view key, size_t skip) {
        size_t hash = get_hash(key);
        size_t index = (hash + skip) % h.keys_cap();

        Key k = get_key_at(index++);

        while(k.hash != hash) {
            if (k.status != KeyStatus::Used) {
                return std::nullopt;
            }
            k = get_key_at(index++);
        }
        return k;
    }

    std::optional<std::pair<size_t, Key>> get_with_index(std::string_view key, size_t skip) {
        size_t hash = get_hash(key);

        size_t index = (hash + skip) % h.keys_cap();
        Key* k = keys + index;
        if (k->status == KeyStatus::Used) {
            return std::make_pair(index, *k);
        }
        return std::nullopt;
    }

    void expand(size_t keys_cap) {
        assert(h.keys_cap() < keys_cap);
        auto all_keys = get_keys();

        size_t old_size = h.keys_cap() * sizeof(Key);
        size_t new_size = keys_cap * sizeof(Key);

        if (ftruncate(fd, new_size) == -1) {
            throw std::system_error(errno, std::generic_category(), "keys ftruncate");
        }

        void* data = mremap(keys, old_size, new_size, MREMAP_MAYMOVE);
        if (data == MAP_FAILED) {
            throw std::system_error(errno, std::generic_category(), "keys mremap");
        }
        keys = static_cast<Key*>(data);

        h.set_keys_cap(keys_cap);
        std::memset(data, 0, new_size);

        for (auto k : all_keys) {
            size_t index = get_unused_index(k.hash);
            // std::printf("INFO: Add key %s at index: %ld, keys cap %ld\n", key.c_str(), index, h.keys_cap());
            auto key = Key{KeyStatus::Used, k.hash, k.key_off, k.val_off};

            std::memcpy(keys + index, &key, sizeof(Key));
            // ks.add(vs.get_by_off(k.key_off), k.key_off, k.val_off);
        }
    }

    std::vector<Key> get_keys() {
        std::vector<Key> result;
        for (size_t i = 0; i < h.keys_cap(); ++i) {
            Key* k = keys + i;
            if (k->status == KeyStatus::Used) {
                result.push_back(*k);
            }
        }
        return result;
    }
};

class FileVals {
private:
    FileHeader& h;
    int fd;
    char* vals;
public:
    FileVals(const std::string dir, FileHeader& _h) : h(_h) {
        std::string file_path = dir + "/vals.bin";
        fd = ensure_file(file_path);

        if (h.vals_cap() < init_vals_cap) {
            ensure_file_size(fd, init_vals_cap);

            h.set_vals_cap(init_vals_cap);
            std::printf("INFO: Init vals capacity: %ld\n", init_vals_cap);
        }

        void* data = mmap(NULL, h.vals_cap(), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) {
            throw std::system_error(errno, std::generic_category(), "vals mmap");
        }
        vals = static_cast<char*>(data);
    }

    size_t add(const std::string& val) {
        std::size_t bytes_to_write = val.size() + 1; // +1 is for'\0' terminated
        assert(h.vals_size() + bytes_to_write <= h.vals_cap());

        size_t val_off = h.vals_size();
        // std::printf("ADD off: %s %ld\n", val.data(), val_off);
        std::memcpy(vals + val_off, val.c_str(), bytes_to_write);
        h.inc_vals_size_by(bytes_to_write);

        return val_off;
    }

    void expand(size_t vals_cap) {
        assert(h.vals_cap() < vals_cap);
        if (ftruncate(fd, vals_cap) == -1) {
            throw std::system_error(errno, std::generic_category(), "vals ftruncate");
        }

        void* data = mremap(vals, h.vals_cap(), vals_cap, MREMAP_MAYMOVE);
        if (data == MAP_FAILED) {
            throw std::system_error(errno, std::generic_category(), "vals mremap");
        }

        vals = static_cast<char*>(data);

        h.set_vals_cap(vals_cap);
    }

    std::string_view get_by_off(size_t off) {
        return std::string_view(vals + off);
    }
};

class FileHash {
private:
    FileHeader h;
    FileKeys ks;
    FileVals vs;

    std::optional<size_t> get_key_index(std::string_view key) {
        size_t skip = 0;
        auto p = ks.get_with_index(key, skip++);
        while(p) {
            if (key == vs.get_by_off(p->second.key_off)) {
                return p->first;
            }
            p = ks.get_with_index(key, skip++);
        }
        return std::nullopt;
    }
public:
    FileHash(const std::string& dir) : h(dir), ks(dir, h), vs(dir, h) {}

    void set(const std::string& key, const std::string& val) {
        size_t val_cap_needed = h.vals_size() + key.size() + val.size() + 2;

        if (h.vals_cap() < val_cap_needed) {
            vs.expand(val_cap_needed);
        }
        auto index = get_key_index(key);
        if (index) {
            size_t val_off = vs.add(val);
            ks.update_key_at(*index, val_off);
        }
        else {
            size_t key_cap_needed = h.keys_size() + 1;
            if (h.keys_cap() <= key_cap_needed) {
                ks.expand(key_cap_needed * 2);
            }

            size_t key_off = vs.add(key);
            size_t val_off = vs.add(val);

            ks.add(key, key_off, val_off);
        }
    }

    std::optional<std::string_view> get_val(std::string_view key) {
        size_t skip = 0;
        auto k = ks.get(key, skip++);
        while(k) {
            if (key == vs.get_by_off(k->key_off)) {
                return vs.get_by_off(k->val_off);
            }
            k = ks.get(key, skip++);
        }
        return std::nullopt;
    }

    std::vector<std::string_view> get_keys() {
        std::vector<std::string_view> result;
        for (auto k : ks.get_keys()) {
            result.push_back(vs.get_by_off(k.key_off));
        }
        return result;
    }

    std::vector<std::pair<std::string_view, std::string_view>> get_all() {
        std::vector<std::pair<std::string_view, std::string_view>> result;
        for (auto k : ks.get_keys()) {
            result.push_back(std::make_pair(vs.get_by_off(k.key_off), vs.get_by_off(k.val_off)));
        }
        return result;
    }
};

int main() {
    std::string hash_dir = "./data";
    ensure_dir(hash_dir);
    auto cache = FileHash(hash_dir);

    cache.set("a", "b");
    cache.set("c", "d");
    cache.set("e", "f");
    cache.set("foo", "bar");
    cache.set("n^3+5lm+4m^2+l^12", "n^3+5lm+4m^2+l^12");

    // auto val = cache.get_val("c");
    // std::printf("Key: %s, Val: %s\n", "c", val ? val->data() : "not found");

    for (auto [k, v] : cache.get_all()) {
        std::printf("key: %s = %s\n", k.data(), v.data());
    }

    return 0;
}