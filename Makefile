# Builds a 32-bit us-bee.exe with MinGW.
#   Linux (cross compile): make
#   Windows (32-bit MinGW, e.g. TDM-GCC):  mingw32-make
ifeq ($(OS),Windows_NT)
  CXX     = g++
  WINDRES = windres
else
  CXX     = i686-w64-mingw32-g++
  WINDRES = i686-w64-mingw32-windres
endif
CXXFLAGS = -std=c++11 -O2 -Wall -m32
LDFLAGS  = -m32 -static -static-libgcc -static-libstdc++ -mwindows
LIBS     = -lcomctl32 -lgdi32 -lole32 -luuid

all: us-bee.exe
.PHONY: all test clean

us-bee.exe: src/main.o src/disk.o src/app.res.o
	$(CXX) -o $@ $^ $(LDFLAGS) $(LIBS)
	-strip $@

src/%.o: src/%.cpp src/disk.h
	$(CXX) $(CXXFLAGS) -c $< -o $@

src/app.res.o: src/app.rc src/app.manifest
	cd src && $(WINDRES) -F pe-i386 app.rc -O coff -o app.res.o

test:
	sh tests/run.sh

clean:
	rm -f src/*.o us-bee.exe
