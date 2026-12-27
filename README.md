A small persistent key-value store written in C++ from scratch to explore memory-mapped I/O and on-disk data structures.

Hash table with open addressing and linear probing
Data is accessed through mmap, with no explicit serialization or read/write calls
Separate files for metadata (header), the hash index and string data
Append-only value storage; updates repoint the index to the new value
Dynamic resizing with ftruncate + mremap, including rehashing

Linux only. This is a learning project, not intended for production use.

- [ ] Key deletion
- [ ] Thread safety (single-threaded, single-process use only)
- [ ] Crash safety (an interrupted write or resize can corrupt the data)
- [ ] Space reclamation (old values stay in the file after updates)
- [ ] Package as a reusable library with proper resource cleanup (`munmap`/`close`, RAII)