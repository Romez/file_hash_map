A persistent key-value store written in C++.

Hash table with open addressing and linear probing
Data is accessed through mmap, with no explicit serialization or read/write calls
Separate files for metadata (header), the hash index and string data
Append-only value storage
Dynamic resizing with ftruncate + mremap, including rehashing

Linux only

- [ ] Thread safety. Try to avoid mutexes.