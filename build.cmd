@echo off
cd /d D:\QuarkLink
windres res.rc -O coff -o res.o
gcc -O2 -municode -mwindows -Wl,--no-default-manifest -o QuarkLink.exe quark_link.c cJSON.c res.o -lwinhttp -lcomctl32 -lole32 -lshell32 -lgdi32 -luuid
if %errorlevel%==0 (echo BUILD OK) else (echo BUILD FAILED)
