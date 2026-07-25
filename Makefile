all: epstein

epstein: epstein.c config.h dynamic_fucking_arrays.h
	clang epstein.c -o epstein -I/usr/local/include -L/usr/local/lib -lraylib -framework Cocoa -framework IOKit -framework CoreVideo -lpthread -lm

clean:
	rm -f epstein

run: epstein
	./epstein

.PHONY: all clean run
