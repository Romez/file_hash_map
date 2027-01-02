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


struct Header {
    size_t keys_cap;
    size_t keys_size;

    size_t vals_cap;
    size_t vals_size;
};

enum class KeyStatus {
    Unused,
    Used,
};

struct Key {
    KeyStatus status;
    size_t hash;
    size_t key_off;
    size_t val_off;
};

constexpr size_t page_size = 4096; // bytes
constexpr size_t init_keys_cap = page_size / sizeof(Key); 

static_assert(init_keys_cap > 0);
static_assert(page_size > 0);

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
        std::printf("INFO: keys cap: %ld\n", h->keys_cap );
        std::printf("INFO: keys size: %ld\n", h->keys_size );
        std::printf("INFO: values cap: %ld\n", h->vals_cap);
        std::printf("INFO: values size: %ld\n", h->vals_size);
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

    Key* at(size_t index) {
        return keys + index;
    }

    size_t find_unused_index(size_t hash) {
        assert(h.keys_size() < h.keys_cap());
        size_t index = hash % h.keys_cap();

        // linear probing
        while(keys[index].status == KeyStatus::Used) {
            // std::printf("INFO: collision %ld\n", index);
            index = (index + 1) % h.keys_cap();
        }

        return index;
    }

    void expand(size_t keys_cap) {
        assert(h.keys_cap() < keys_cap);
        std::vector<Key> all_keys = get_keys();

        size_t old_size = h.keys_cap() * sizeof(Key);
        size_t new_size = keys_cap * sizeof(Key);

        // std::printf("INFO: Expand keys cap: %ld\n", new_size);

        if (ftruncate(fd, new_size) == -1) {
            throw std::system_error(errno, std::generic_category(), "keys ftruncate");
        }

        #if defined(__linux__)
            void* data = mremap(keys, old_size, new_size, MREMAP_MAYMOVE);
            if (data == MAP_FAILED) {
                throw std::system_error(errno, std::generic_category(), "keys mremap");
            }
        #elif defined(__APPLE__)
            if (munmap(keys, old_size) == -1) {
                throw std::system_error(errno, std::generic_category(), "keys munmap");
            }
            void* data = mmap(NULL, new_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (data == MAP_FAILED) {
                throw std::system_error(errno, std::generic_category(), "keys mmap");
            }
        #else
            #error "Unsupported platform"
        #endif

        keys = static_cast<Key*>(data);

        h.set_keys_cap(keys_cap);
        std::memset(keys, 0, new_size);

        for (auto k : all_keys) {
            size_t index = find_unused_index(k.hash);
            // std::printf("INFO: Add key %ld at index: %ld\n", k.hash, index);
            auto key = Key{KeyStatus::Used, k.hash, k.key_off, k.val_off};

            std::memcpy(keys + index, &key, sizeof(Key));
        }
    }

    void ensure_cap(size_t cap_needed) {
        if (h.keys_cap() <= cap_needed) {
            expand(cap_needed);
        }
    }
public:
    FileKeys(const std::string dir, FileHeader& _h) : h(_h) {
        std::string file_path = dir + "/keys.bin";
        fd = ensure_file(file_path);
        if (h.keys_cap() < init_keys_cap) {
            ensure_file_size(fd, sizeof(Key) * init_keys_cap);

            h.set_keys_cap(init_keys_cap);
            // std::printf("INFO: Init keys capacity: %ld\n", init_keys_cap);
        }

        void* data = mmap(NULL, h.keys_cap() * sizeof(Key), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) {
            throw std::system_error(errno, std::generic_category(), "mmap keys");
        }
        keys = static_cast<Key*>(data);
    }

    void add(std::string_view key, size_t key_off, size_t val_off) {
        // if ((float)h.keys_size() / (float)h.keys_cap() >= 0.7) {
        if (h.keys_size() * 10 / h.keys_cap() >= 7) {
            ensure_cap(h.keys_cap() * 2);
        }

        assert(h.keys_size() < h.keys_cap());

        size_t hash = get_hash(key);

        size_t index = find_unused_index(hash);

        // std::printf("INFO: Add key %s at index: %ld, hash %ld\n", key.data(), index, hash);
        auto k = Key{KeyStatus::Used, hash, key_off, val_off};
        std::memcpy(keys + index, &k, sizeof(Key));
        h.inc_keys();
    }

    std::vector<Key> get_keys() {
        std::vector<Key> result;
        for (size_t i = 0; i < h.keys_cap(); ++i) {
            Key k = keys[i];
            if (k.status == KeyStatus::Used) {
                result.push_back(k);
            }
        }
        return result;
    }

    template <typename T>
    std::optional<Key*> find(std::string_view key, T is_same_key) {
        size_t hash = get_hash(key);
        size_t index = hash % h.keys_cap();

        Key* k = &keys[index];

        while(k->status == KeyStatus::Used) {
            if (k->hash == hash && is_same_key(k)) {
                return k;
            }
            index = (index + 1) % h.keys_cap();
            k = &keys[index];
        }
        return std::nullopt;
    }
};

class FileVals {
private:
    FileHeader& h;
    int fd;
    char* vals;

    void expand(size_t new_size) {
        size_t old_size = h.vals_cap();
        assert(old_size < new_size);
        if (ftruncate(fd, new_size) == -1) {
            throw std::system_error(errno, std::generic_category(), "vals ftruncate");
        }

        #if defined(__linux__)
            void* data = mremap(vals, old_size, new_size, MREMAP_MAYMOVE);
            if (data == MAP_FAILED) {
                throw std::system_error(errno, std::generic_category(), "vals mremap");
            }
        #elif defined(__APPLE__)
            if (munmap(vals, old_size) == -1) {
                throw std::system_error(errno, std::generic_category(), "vals munmap");
            }
            void* data = mmap(NULL, new_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (data == MAP_FAILED) {
                throw std::system_error(errno, std::generic_category(), "vals mmap");
            }
        #else
            #error "Unsupported platform"
        #endif

        vals = static_cast<char*>(data);

        h.set_vals_cap(new_size);
    }

    void ensure_cap(size_t val_cap_needed) {
        if (h.vals_cap() < val_cap_needed) {
            expand(val_cap_needed);
        }
    }
public:
    FileVals(const std::string dir, FileHeader& _h) : h(_h) {
        std::string file_path = dir + "/vals.bin";
        fd = ensure_file(file_path);

        if (!h.vals_cap()) {
            ensure_file_size(fd, page_size);
            h.set_vals_cap(page_size);
            // std::printf("INFO: Init vals capacity: %ld\n", page_size);
        }

        void* data = mmap(NULL, h.vals_cap(), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) {
            throw std::system_error(errno, std::generic_category(), "vals mmap");
        }
        vals = static_cast<char*>(data);
    }

    size_t add(std::string_view val) {
        if (h.vals_size() * 10 / h.vals_cap() >= 7) {
            ensure_cap(h.vals_cap() + page_size);
        }

        std::size_t bytes_to_write = val.size() + 1; // +1 is for'\0' terminated
        assert(h.vals_size() + bytes_to_write <= h.vals_cap());

        size_t val_off = h.vals_size();
        std::memcpy(&vals[val_off], val.data(), bytes_to_write);
        h.inc_vals_size_by(bytes_to_write);

        return val_off;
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
public:
    FileHash(const std::string& dir) : h(dir), ks(dir, h), vs(dir, h) {}

    void set(std::string_view key, std::string_view val) {
        auto k = ks.find(key, [key, this](Key* k) {
            return key == vs.get_by_off(k->key_off);
        });
        if (k) {
            size_t val_off = vs.add(val);
            (*k)->val_off = val_off;
        }
        else {
            size_t key_off = vs.add(key);
            size_t val_off = vs.add(val);

            ks.add(key, key_off, val_off);
        }
    }

    std::optional<std::string_view> get_val(std::string_view key) {
        auto k = ks.find(key, [key, this](Key* k) {
            return key == vs.get_by_off(k->key_off);
        });
        if (k) {
            return vs.get_by_off((*k)->val_off);
        }

        return std::nullopt;
    }

    std::vector<std::string_view> get_keys() {
        std::vector<std::string_view> result;
        for (const auto& k : ks.get_keys()) {
            result.push_back(vs.get_by_off(k.key_off));
        }
        return result;
    }

    std::vector<std::pair<std::string_view, std::string_view>> get_all() {
        std::vector<std::pair<std::string_view, std::string_view>> result;
        for (const auto& k : ks.get_keys()) {
            auto kv = std::make_pair(vs.get_by_off(k.key_off), vs.get_by_off(k.val_off));
            result.push_back(kv);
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