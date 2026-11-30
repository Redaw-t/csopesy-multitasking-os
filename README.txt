CSOPESY Emulator: Multitasking OS
=================================

Group members
-------------
- Jann Miro Quilantang
- VL Kirsten Camille Saguin
- Nathaniel Singh
- Nathan Trinidad

Entry point
-----------
src/main.cpp contains main(), which starts the console (src/console/Console.cpp).

Requirements
------------
- g++ with C++17 and POSIX threads (MSYS2 UCRT64 recommended; add C:\msys64\ucrt64\bin to PATH)
- CMake 3.16+ and Ninja (optional; a plain g++ command is given below)

Building
--------
From the project folder (the one containing CMakeLists.txt and config.txt):

    cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
    cmake --build build

Or with g++ only:

    g++ -std=c++17 -O2 -Isrc src/*.cpp src/config/*.cpp src/console/*.cpp src/memory/*.cpp src/process/*.cpp src/report/*.cpp src/scheduler/*.cpp src/util/*.cpp -static-libgcc -static-libstdc++ -pthread -o csopesy.exe

Running
-------
Run from the project folder so config.txt is found:

    build\csopesy.exe        (CMake build)
    csopesy.exe              (g++ build)

Then type "initialize" to load config.txt. To change parameters, exit, edit config.txt and
run the program again; no rebuild is needed.

Main commands
-------------
initialize                                      Load config.txt and start the CPU scheduler
screen -s <name> <memory>                       Create a process and open its screen
screen -c <name> <memory> "<instructions>"      Create a process running 1-50 ';'-separated instructions
screen -r <name>                                Re-open a process screen
screen -ls                                      CPU utilization and process list
scheduler-start / scheduler-test                Start generating processes
scheduler-stop                                  Stop generating processes
report-util                                     Save the screen -ls report to csopesy-log.txt
process-smi                                     CPU / memory utilization and memory per process
vmstat                                          Memory, CPU tick and paging statistics
exit                                            Quit

Memory sizes are powers of 2 between 64 and 65536 bytes. The backing store is written to
csopesy-backing-store.txt next to config.txt.

See README.md for the full documentation.
