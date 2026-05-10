CC = gcc
CFLAGS = -Wall -Wextra -O2

all: myinit

myinit: myinit.c
	$(CC) $(CFLAGS) -o myinit myinit.c

clean:
	rm -f myinit
