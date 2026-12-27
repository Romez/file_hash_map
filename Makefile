CFLAGS = -Wall -Wextra -std=c++20

all: build

build: fh.o
	g++ ./fh.o -o fh

fh.o: fh.cpp
	g++ $(CFLAGS) ./fh.cpp -c -o fh.o

run: build
	./fh

clear:
	rm -f ./fh ./fh.o

.PHONY: clear run
