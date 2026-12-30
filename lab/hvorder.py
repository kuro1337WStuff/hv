#!/usr/bin/env python3
"""The analyst's end of the line: orders to the in-place hypervisor while Windows runs.

The frames and the rules of a session are in firmware/ip_order.h, what the hypervisor does with an order
in firmware/ip_serial.h. The line is a serial one, for an image of `firmware\\build.cmd inplace serial`, or a
network cable, for an image that takes its orders in packets; that needs hvlink.py beside this file. Standard
library only.

    hvorder.py LINK [--state FOLDER] [--log FILE] [--raw FILE] [--wait SECONDS] [COMMAND ...]
    hvorder.py --replay FILE

LINK is COM3 or /dev/ttyUSB0 (115200 baud, or COM3:baud), a named pipe \\\\.\\pipe\\name, tcp:host:port, or
link:FILE for the network cable. FILE has the addresses of both ends: it is the text file that also stands
on the medium of that machine as hvlink.txt (firmware/ip_link_file.h). --state FOLDER belongs to it, and
keeps the key and the counter of the orders. That machine sends the key only once, when it starts, so this
program has to wait for it then; later ones find it in FOLDER.
Each COMMAND is one argument, "arm calls.exe!target" for example. Without any they are read from the
standard input, one in a line, and the session is kept until its end.

    state | processors | processes | registers CPU
                               `processors` has for each the longest time outside that machine's system since
                               the last `processors`, in one piece: out=, in which nothing of that system ran
                               there, and held=, the longest piece of such a time that held back NMI, INIT and
                               external SMI too. It can be of a time whose out= is only in the next answer.
                               Behind each is the code of the exit (AMD APM vol. 2, 24593 Rev. 3.46, Table C-1,
                               physical pp. 1262 to 1264). A stop of that system that is longer than out= was
                               not made by one exit; many short ones in a row show in exits= only. The time
                               that this question itself takes is in the next answer. With more than 73
                               processors the two do not fit into one answer: they are left out for all, and
                               the first line says so
    physical ADDRESS BYTES | memory PROCESS ADDRESS BYTES
    find FILE [SECONDS]        the process that executes this program; looks again until it is met.
                               Of several it takes the one met last, and names the others
    watch PROCESS [SECOND]     gives this process nested tables of its own, one process at a time. SECOND is
                               its other top page table, if that system has two for a process. End it when the
                               program has ended: its table can become that of another process, and then
                               that one is watched
    unwatch | watching         ends that; its state: how often a processor went in and out, writes by
                               others to the table (outside=), and stray=, exits that show the process
                               running unwatched, which a page that is global in two processes can cause.
                               early= counts hits of a site without --view that show nothing: they may have
                               come before the first instruction
    track [--last] | untrack   while the process is watched: copies each page that runs for the first time, and
                               each that was written and runs again, before its first instruction. The store
                               has 512 pages of 4 KiB and 1024 records. When it is full the first ones stay,
                               with --last the last ones. Pages of libraries that run for the first time
                               take room as well, and what came into a page while that was open gets half of
                               it at most. It ends with the watch, or by itself: `tracking` says why.
                               After `no more tables` only a new start of that machine helps. Code at CPL 0,
                               of a driver for example, is counted (kernel=) and not copied, and a page that
                               ran there first and then in the process has no copy either, if it was not
                               written between, or only while it was open for that code. What a device writes
                               (DMA) into a page that has run is found by comparing these pages again and
                               again, and copied as `by a device`: tsc= is when it was found, and since= when
                               the page was last known as it was. It may have run in between, and what was
                               replaced once more by then is gone. The copy is partly old if the device was
                               still writing; when the page runs it is copied again. `by a device` says that no
                               processor of that machine's system wrote it, so it can be the firmware (SMM)
                               too. Nothing is promised for a device that writes past the caches (NoSnoop).
                               With `frame passed on` the address leads to another frame by now, or to none
                               that can be read: that system can have given the frame away, and the content can
                               be of another process. With `ran at CPL 0 before` what the page had before was
                               seen to run at CPL 0 only, and was not copied; the process can have run it too,
                               unseen. To compare, each processor leaves the program at its interrupts while
                               tracking is on: the program can notice that in its own timing
    tracking                   its state and its counts. A page that writes into itself is open for a time:
                               what it has written, run and wiped within one opening is not copied. A
                               `may have missed` line names each such page, each that a device wrote
                               (device=), each with a record that the store does not have or that could not be
                               read when it was compared (lost=), each that there was no time to compare at the
                               end, and each that cannot be copied
    caught [NUMBER]            the records from this number on
    save FOLDER [SECONDS] [FROM..TO ...]
                               writes the copies into files named by their SHA-256, and the records to
                               caught-ID.txt, or to caught-ID-2.txt and so on if that one has records of
                               another start of that machine, or older ones. With FROM..TO only pages at
                               these addresses, and those whose address is not known. What a device wrote
                               has the address of the last run in its page, which can have been another one:
                               it is taken too if a record from these addresses has the same frame, or if
                               the page `ran at CPL 0 before`. Takes no more copies behind SECONDS (300):
                               one is 5.5 KB on a serial line. First those of pages that were written and
                               run again. Says what is missing, names the pages as
                               `tracking` does, and fails for it; again with the same FOLDER it goes on
                               where it was
    copy PROCESS [FROM..TO] FOLDER [SECONDS]
                               the memory of a process as it is at one moment. That machine stands still
                               while its hypervisor copies the pages into a store of its own, 50 ms at most
                               and the time until all processors have stopped; then they are fetched while
                               it runs. Before the next hold it runs at least as long as it stood still.
                               Without FROM..TO all that a program can have; the kernel's half only
                               by such a range. What one hold cannot take comes in further parts, each of a
                               moment of its own: two pages of one part were in memory together, and of two
                               parts nobody can say that. Give a range for what has to be in one part.
                               Says behind the first pages how long the others take: on a serial line half
                               a second each at best. It can be broken off, by SECONDS too: again with the
                               same FOLDER it goes on, and takes the rest of a part from the store as long
                               as nobody has made another copy. If the session ends by itself, it says so,
                               begins another one and goes on. Part N is part-N.txt, a line for each page
                               and each entry that has none, and part-N.bin, the pages with copy=1, 2 and so
                               on one after the other. Pages of zeros are in the list only. Not there, and
                               told: devices and the hypervisor's own memory, which it never reads
                               (refused=), and pages that are not present in the page tables (absent=).
                               Those can still be in memory: Windows keeps a page there for a time that it
                               has taken from a program, and a program can have its own taken on purpose, so
                               that they are missing here. The list has the entry of each as it is. If it
                               names a frame, in the format of that system, `frames` fetches that, at a
                               later moment: by then it can be somebody else's.
                               records= counts lines of the list, and the others pages of 4 KiB: neighbours
                               without a page that have the same entry share a line, with pages=.
                               moved= counts entries of the top page table that lead elsewhere since the copy
                               before. In part 1 that is one of another folder, and nothing follows from it.
                               Fails if the process seems to have ended between two parts. Devices go on
                               writing (DMA) during a hold. So all pages are read twice, and one that was
                               another the second time has changing=1: it can be half old. compared= tells
                               for how many the time was enough. A transfer that begins before the hold and
                               ends behind it can leave a page half filled without that mark
    frames ADDRESS PAGES FOLDER [SECONDS]
                               the same for physical pages, whoever they belong to
    arm [--view] ADDRESS [PROCESS [CPL]] | disarm SITE | again SITE | site SITE
                               with --view it hits only in the process that is watched, and the same
                               address costs nothing in any other. It goes down with the watch
    trap [--records N] ADDRESS [CPL] | untrap SITE | traps
                               while tracking is on: a breakpoint of the watched process beyond the four of
                               `arm`, for up to 16 pages of 4 KiB with 4 sites each. Each site of `arm` takes
                               one of the 4 away in every page. The page need not be there yet: the site goes
                               with the address when that system puts another frame there. The first N hits
                               have a record, 16 without --records and 64 at most, and behind them they are
                               counted. The numbers of these sites begin at 64. `traps` shows each: hits=;
                               visits=, how often a processor came into its page; resumed=, visits that began
                               with RF set, behind a hit or an exception of the same instruction; waits=, times
                               without a register for it: above 0, hits can be missing; silent=, times that
                               its instruction ran without a hit, as RF was set when the program came to it.
                               Each has a record too, one of the N, marked `silent`. The program can have a
                               breakpoint of its own there, which hides this one, or the page was not present
                               and that system has brought it: the hypervisor does not know which. They end with
                               the tracking. When the traps take more than three quarters of the time over three
                               seconds, on all processors together, the page whose traps cost the most is
                               paused: a loop over a site comes to that within about five seconds, and fewer
                               than 300 visits, hits and ways out in a second never do. Spread evenly, traps can
                               come to it from about a tenth of the time on. As long as the hypervisor has not
                               seen a short time behind a trap, a site deep in a function that is called more
                               than about 100 times in a second can be paused as well. A page from which the
                               program goes on in the first page of physical memory is paused too. `traps` says
                               so and `records` does not; `again SITE` sets its sites again, and until then
                               another `trap` in that page is refused as TRAP PAUSED.
                               `registers` shows lstar= and cstar=, where a SYSCALL enters from 64-bit code and
                               from compatibility mode: with CPL 0 a site there hits at those of the watched
                               process. In its records rcx is the return address and r11 the flags.
                               No hit, and only the visit is counted: at an instruction that the program comes
                               to inside the page behind a MOV SS or POP SS, or by an IRET that sets RF. Not
                               even a visit: in a frame that ran through another address first and was mapped
                               at this one later. An instruction that raises a page fault hits once: behind
                               the handler it goes on with RF set, which is a visit more. Each visit and each
                               hit takes time, which the program can notice
    calls [FROM TO] | calls again | uncalls
                               while tracking is on: which functions of its libraries the watched process
                               calls, from where, and how often. `calls FROM TO` names a library by its first
                               address and the one behind its last, in whole pages, up to 256 of them. All
                               other code is the program. `calls` shows each function together with its
                               return address: count=, and the times of the first and of the last call. There
                               is no record of a single call. Not seen: calls from one library to another,
                               calls into one that has not been named yet, and library code that the program
                               has copied.
                               What a count is worth: the hypervisor sees that a processor goes from the
                               program into a library, and not why. So a thread switch, an exception or an
                               APC can look like a call, and so does the way back into a library from a
                               function of the program that it has called. So does a thread that has waited
                               in a system call, each time that another process has run meanwhile. Its
                               return address is a true one, but it lies in the library that has called:
                               such a place is marked. The program has not called there, unless a library
                               has called it and it ended with a jump. In front of each other return
                               address this program looks for a CALL, as the memory is now, and marks where
                               there is none. Without a mark it need not be a call: other bytes can look
                               like one. Behind the end of the counting nobody looks, for another process
                               can be watched by then: each place says so. No name is guessed.
                               calls= has all, unplaced= those of them beyond 6144 different places, and
                               returns= counts the ways from a library into the program. Calls and traps have
                               one budget of time, that of `traps`. If the calls have cost the most when it is
                               used up, all of them are paused: the first line of `calls` says PAUSED and
                               until when was counted, and nothing is counted before `calls again`. missed=
                               is how long such pauses were. share= is what the last window of 3 s or more came
                               to by the rule of that pause: the part of the time that calls and traps counted
                               for together. Above 0.750 one of them is paused. Only a call or a hit ends a
                               window, so behind a rest it is an old one. It is 0 before the first one is over.
                               least= is how many ticks of the TSC an exit is taken to cost, as long as no hit
                               of a trap has shown it, 0 before the first one. The pause can fail to come. The
                               sign is a program that crawls while the share stays below 0.750. A `least` of a
                               few ticks where it was thousands makes the share too small, but it is seldom
                               seen: some thousand exits later it is back. `uncalls` ends the counting.
                               The counts stay behind it and behind the end of the tracking, until the next
                               `calls FROM TO`
    records [SECONDS]          those that wait, and those that come in that time. Says at once that a site
                               of this session is not up any more, paused for example, and fails at the
                               end for it, which is at once if none is up. Behind that time it takes at
                               most 64 more, for a site can be hit faster than the line carries records.
                               lost= counts from the start of that machine
    sleep SECONDS              keeps the session
    leave [--keep] SECONDS     ends it, reads only the log for that time, and knocks again. With --keep the
                               sites go on hitting; 64 records wait, and the rest is counted as lost. The
                               watch stays too. If this program does not come back, they stay until the next
                               one begins. Fails if they or the watch are gone, because that machine has
                               started anew for example
    quiet                      ends it, and the listening too. The last command

Numbers are hexadecimal with 0x, else decimal; a path with blanks needs double quotes. After `find FILE`
its name stands for the process, and FILE!export or FILE+offset for an address in it. A file is the
analyst's own copy: nothing is read from the guest but the memory where a process was met, which is
compared with the file.

A session ends by itself when no order has come for 20 s, because this PC or the line stood still, and when
that machine starts anew. Its sites and its watch are gone then. Any command but `copy` and `frames` is refused
for it, and the next one finds another session.

The hypervisor listens all the time, which costs at most two exits for each interrupt of processor 0.
This program knocks for --wait seconds. Behind `quiet` there is no such exit any more, and a knock is
heard only at an exit that comes anyway. A quiet Windows makes next to none: then this program may have to
knock until that machine starts anew.

Lines of the hypervisor's log can come between any two bytes of a frame. They go to --log, or to the
standard error. --raw keeps every byte that came, which --replay reads again without a hypervisor. Of the
network cable it keeps the log and the answers in the same form, and never the key.

`state` counts what that machine has dropped. By the network cable: shape=, packets that are none of ours, and
orders that came before this program's first packet back, when that one was lost at the start; forged=, those
without the right HMAC; old=, those with a counter from before. Its second line counts what this program has
dropped. Only somebody else on the cable makes forged ones, or a key of another start.

By the network cable the last line of all is `log gaps=N missing=N`: how many times text of the log is missing
that came to this program too late or not at all, and its characters. Each place is named in the log itself,
HVLINK:LOG:MISSING=. What is missing behind the last text nobody can count. The exit code does not say it.

Exit code: 0; 1 an order was refused or a command failed; 2 nobody has answered, the line is gone, nothing
shows that `quiet` was carried out, or --log, --raw or --state cannot be written. A line that goes away behind `quiet`
is no failure, if the answer or the log has said that the order was carried out: then the code is that of what
came before."""
import argparse
import collections
import contextlib
import hashlib
import itertools
import os
import queue
import re
import shlex
import struct
import sys
import threading
import time
import zlib

BEGIN, END, TAKEN = 0xC0, 0xC1, 0xE0
HELLO, BYE, STATE, PROCESSORS, REGISTERS, PHYSICAL, MEMORY, PROCESSES, RESUME = range(1, 10)
ARM, DISARM, AGAIN, SITE, RECORD, WATCH, UNWATCH, WATCHING, TRACK, UNTRACK, TRACKING, CAUGHT, COPY, OPENED = range(16, 30)
PART, FRAMES, PART_NOW, PART_LIST, PART_PAGE, TRAP, UNTRAP, TRAP_AGAIN, TRAPS = range(30, 39)
CALLS, UNCALLS, CALLS_AGAIN, CALLED = range(39, 43)
REFUSED = 0xFF
KEEP, SILENCE = 1, 2  # of Bye
VIEW = 0x100  # beside the privilege level of a site
KEEP_FIRST, KEEP_LAST = 1, 2  # of Track
VERSION, PAGE = 10, 0x1000
TRAP_FIRST = 64    # the number of the first site of `trap` (IpTrapFirst). Those of `arm` are below
TRAP_RECORDS = 16  # of a site, if the command names no other number
LONGEST = 8 * (PAGE + 8) // 6  # six-bit values of the longest answer: a page of memory
NAMES = {HELLO: 'hello', BYE: 'bye', STATE: 'state', PROCESSORS: 'processors', REGISTERS: 'registers', PHYSICAL: 'physical',
         MEMORY: 'memory', PROCESSES: 'processes', RESUME: 'resume', ARM: 'arm', DISARM: 'disarm', AGAIN: 'again', SITE: 'site', RECORD: 'record',
         WATCH: 'watch', UNWATCH: 'unwatch', WATCHING: 'watching', TRACK: 'track', UNTRACK: 'untrack', TRACKING: 'tracking',
         CAUGHT: 'caught', COPY: 'copy', OPENED: 'opened', PART: 'part', FRAMES: 'frames', PART_NOW: 'last part',
         PART_LIST: 'list of a part', PART_PAGE: 'page of a part', TRAP: 'trap', UNTRAP: 'untrap', TRAP_AGAIN: 'trap again',
         TRAPS: 'traps', CALLS: 'calls', UNCALLS: 'uncalls', CALLS_AGAIN: 'calls again', CALLED: 'list of calls'}
STATES = ('foreign', 'inited', 'starting', 'guest', 'leaving', 'ready', 'reset', 'stopped')  # IpSmpState
DOWN = ('up', 'order', 'paused: breakpoint repeated', 'foreign hits', 'session', 'watch ended')  # IpDebugDown
OVER = ('on', 'order', 'too many writes from outside', 'session')                            # IpViewOver
ENDED = ('on', 'order', 'watch ended', 'no more tables', 'too many frames', 'too much time',  # IpTrackOver
         'an instruction got nowhere')
WHY = ('?', 'first', 'again', 'opened', 'closed', 'by a device')                             # IpTrackWhy
STORED = ('?', 'new', 'known', 'no room')                                                    # IpTrackStored
SEEN = ('records copies full full_first skipped first again kernel written walked outside opened closed changed same '
        'longest stale blind frames spent compared hashed device gap gap_hashed comparing left gone').split()  # IpTrackSeen
TICKS = ('longest', 'spent', 'gap', 'gap_hashed', 'comparing')                               # of SEEN
TOLD = ('number end process from to next records kept zero absent refused moved tsc closing hold '
        'cr0 cr4 efer compared changing').split()                                            # IpCopyTold
PART_END = ('never', 'done', 'store full', 'list full', 'time over')                         # IpCopyEnd
WHAT = ('?', 'kept', 'zero', 'absent', 'refused')                                            # IpCopyWhat
PAGE_LINE = 'address frame entry pages size rights copy changing'.split()                    # page_line()
TRAPPED = 'number id address frame cpl hot most made hits interrupted waits visits resumed silent'  # IpTrapTold
TRAP_ENDED = ('on', 'order', 'tracking ended')                                               # IpTrapOver
CALLS_SEEN = ('number state ranges places calls unplaced returns began stopped pauses missed '  # IpCallsSeen
              'share least').split()                                                         # of IpTraps
CALLS_STATE = ('never', 'on', 'PAUSED', 'order', 'tracking ended')                           # IpCallsState
BEHIND = 'it ran without a hit, behind a breakpoint of the program itself or a page fault there'  # `silent`
UNKNOWN = 2**64 - 1  # `moved`, if the last copy was of something else
COUNTS = 'session orders damaged listened looks busy'.split()                                # of State,
BYTES, PACKETS = 'gone bytes begun'.split(), 'shape forged old'.split()  # and behind them, by the kind of the line
GENERAL = 'rax rcx rdx rbx rsp rbp rsi rdi r8 r9 r10 r11 r12 r13 r14 r15'.split()
OTHERS = 'rip rflags cr0 cr2 cr3 cr4 efer dr6 dr7'.split()
SEGMENTS = 'es cs ss ds fs gs gdtr ldtr idtr tr'.split()

KNOCK = 0.5   # seconds from one knock to the next
SILENT = 5.0  # without a byte for an order: send it again. An idle processor may take few interrupts
TRIES = 4
ALIVE = 5.0   # the hypervisor ends a session after 20 s without an order (IP_SERIAL_QUIET)
LAST = 1.0    # behind Bye: the log says that the session is over
WAITING = 64  # records that can wait (IpDebugRecords)
PAUSE = 5.0   # that machine runs at least as long as it stood still for a copy, which is less than this
SAMPLE = 0.5  # pages that took so long together say how long the others take


class Nobody(Exception):
    """No answer, or the line is gone."""


class Deaf(Nobody):
    """An order was taken to its end, and since then nobody has taken a byte."""


class Refused(Exception):
    """The hypervisor has refused an order, or a command cannot be carried out."""


# ---- frames ----
def frame(kind, number, body=b''):
    raw = struct.pack('<BBH', kind, number, len(body)) + body
    raw += struct.pack('<I', zlib.crc32(raw))
    bits = int.from_bytes(raw, 'little')
    return bytes([BEGIN, *(0x80 | bits >> at & 63 for at in range(0, 8 * len(raw), 6)), END])


def unframe(six):
    """Kind, number and body from the six-bit values of a frame; None: it is damaged."""
    bits = sum(value << 6 * i for i, value in enumerate(six))
    raw = bits.to_bytes(6 * len(six) // 8 + 1, 'little')[:6 * len(six) // 8]
    if len(raw) < 8:
        return None
    kind, number, length = struct.unpack_from('<BBH', raw)
    if length != len(raw) - 8 or struct.unpack_from('<I', raw, 4 + length)[0] != zlib.crc32(raw[:4 + length]):
        return None
    return kind, number, raw[4:4 + length]


class Ear:
    """Sorts what comes: text of the log, acknowledgements, frames."""

    def __init__(self, text):
        self.text, self.six, self.taken = text, None, 0
        self.damaged = 0

    def hear(self, data, sent=0):
        """The frames that end in `data`. `sent`: bytes of our frame that are out."""
        frames, text = [], bytearray()
        for byte in data:
            if byte < 0x80:
                text.append(byte)
            elif byte & 0xF0 == TAKEN:
                more = byte - self.taken & 15
                if more <= sent - self.taken:  # else it is one for the try before
                    self.taken += more
            elif byte == BEGIN:
                self.six = []
            elif self.six is not None and byte < BEGIN:
                self.six.append(byte & 63)
                if len(self.six) > LONGEST:  # its end is lost
                    self.six = None
                    self.damaged += 1
            elif self.six is not None and byte == END:
                whole = unframe(self.six)
                self.six = None
                if whole:
                    frames.append(whole)
                else:
                    self.damaged += 1
        if text:
            self.text(bytes(text))
        return frames


# ---- lines: read() gives at once what is there, write() says how many bytes it has taken ----
class Tcp:
    def __init__(self, host, port):
        import socket
        self.socket = socket.create_connection((host, port), 5)
        self.socket.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.socket.setblocking(False)

    def read(self):
        try:
            data = self.socket.recv(4096)
        except BlockingIOError:
            return b''
        except OSError as error:
            raise Nobody(f'the line is gone: {error}') from None
        if not data:
            raise Nobody('the other end has closed the line')
        return data

    def write(self, data):
        try:
            return self.socket.send(data)
        except BlockingIOError:
            return 0
        except OSError as error:
            raise Nobody(f'the line is gone: {error}') from None

    def close(self):
        self.socket.close()


class Windows:
    """A serial port or the client's end of a named pipe."""

    def __init__(self, name, baud=None):
        import ctypes
        from ctypes import wintypes
        self.c, self.w = ctypes, wintypes
        self.k = ctypes.WinDLL('kernel32', use_last_error=True)
        self.k.CreateFileW.restype = wintypes.HANDLE
        self.k.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
        for call in (self.k.ReadFile, self.k.WriteFile):
            call.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p]
        for call in (self.k.SetCommState, self.k.SetCommTimeouts):
            call.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
        self.k.SetNamedPipeHandleState.argtypes = [wintypes.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
        self.k.CloseHandle.argtypes = [wintypes.HANDLE]
        self.pipe = baud is None
        self.handle = self.k.CreateFileW(name, 0xC0000000, 0, None, 3, 0, None)
        if self.handle == wintypes.HANDLE(-1).value:
            raise ctypes.WinError(ctypes.get_last_error())
        if self.pipe:  # PIPE_NOWAIT: a write to an end that reads nothing must not wait
            good = self.k.SetNamedPipeHandleState(self.handle, ctypes.byref(wintypes.DWORD(1)), None, None)
        else:
            control = (ctypes.c_ubyte * 28)()  # DCB
            struct.pack_into('<I', control, 0, 28)
            times = (wintypes.DWORD * 5)(0xFFFFFFFF, 0, 0, 0, 1000)  # a read takes what is there
            good = (self.k.BuildCommDCBW(f'baud={baud} parity=N data=8 stop=1 xon=off octs=off odsr=off dtr=on rts=on', control)
                    and self.k.SetCommState(self.handle, control) and self.k.SetCommTimeouts(self.handle, times))
        if not good:
            error = ctypes.WinError(ctypes.get_last_error())
            self.close()
            raise error

    def _move(self, call, buffer, size):
        done = self.w.DWORD()
        if not call(self.handle, buffer, size, self.c.byref(done), None):
            error = self.c.get_last_error()
            # ERROR_NO_DATA: nothing is there. For a write it means that the other end is closing.
            if not (self.pipe and call is self.k.ReadFile and error == 232):
                raise Nobody(f'the line is gone: {self.c.WinError(error)}')
        return done.value

    def read(self):
        buffer = self.c.create_string_buffer(4096)
        size = self._move(self.k.ReadFile, buffer, 4096)  # first: buffer.raw is a copy
        return buffer.raw[:size]

    def write(self, data):
        return self._move(self.k.WriteFile, self.c.create_string_buffer(data, len(data)), len(data))

    def close(self):
        self.k.CloseHandle(self.handle)


class Posix:
    def __init__(self, name, baud):
        import termios
        import tty
        self.fd = os.open(name, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        tty.setraw(self.fd)
        mode = termios.tcgetattr(self.fd)
        mode[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        mode[4] = mode[5] = getattr(termios, f'B{baud}')
        termios.tcsetattr(self.fd, termios.TCSANOW, mode)

    def read(self):
        try:
            return os.read(self.fd, 4096)
        except BlockingIOError:
            return b''
        except OSError as error:
            raise Nobody(f'the line is gone: {error}') from None

    def write(self, data):
        try:
            return os.write(self.fd, data)
        except BlockingIOError:
            return 0
        except OSError as error:
            raise Nobody(f'the line is gone: {error}') from None

    def close(self):
        os.close(self.fd)


def packets():
    """hvlink.py. Not imported above: for a serial line this file alone is enough."""
    if __package__:
        from . import hvlink
    else:
        import hvlink
    return hvlink


def open_link(name):
    if name.startswith('link:'):
        try:
            ends = packets().addresses(name[5:])
        except (OSError, ValueError) as error:  # no waiting makes the file better
            raise Refused(f'{name}: {error}') from None
        return packets().Udp(*ends)
    if name.startswith('tcp:'):
        host, port = name[4:].rsplit(':', 1)
        return Tcp(host, int(port))
    if name.startswith('\\\\'):
        return Windows(name)
    port, _, baud = name.partition(':')
    return Windows('\\\\.\\' + port, int(baud or 115200)) if os.name == 'nt' else Posix(port, int(baud or 115200))


# ---- a session ----
class Session:
    def __init__(self, link, text, raw=None):
        self.link, self.raw, self.ear = link, raw, Ear(text)
        self.window, self.number, self.last = 1, 0, 0.0
        self.version = self.cpus = self.hz = self.tsc = self.exits = None
        self.on = self.kept = False  # kept: there are sites that wait for the next session
        self.dropped, self.gaps = {}, None  # of hvlink.py

    def _hear(self, sent=0):
        data = self.link.read()
        if data and self.raw:
            self.raw.write(data)
            self.raw.flush()
        return data, self.ear.hear(data, sent) if data else []

    def _try(self, line, number, silent):
        """Send one frame, and wait for its answer until nothing has come for `silent` seconds."""
        sent = self.ear.taken = 0
        self.ear.six = None
        heard = time.monotonic()
        while True:
            if sent < len(line) and sent - self.ear.taken < self.window:
                sent += self.link.write(line[sent:sent + self.window - (sent - self.ear.taken)])
            before, six = self.ear.taken, len(self.ear.six or ())
            data, frames = self._hear(sent)
            for kind, got, body in frames:
                if got == number and kind != REFUSED or kind == REFUSED and got in (number, 0):
                    return kind, got, body
            now = time.monotonic()
            # A line of the log is no sign that somebody listens.
            if self.ear.taken != before or len(self.ear.six or ()) > six:
                heard = now
            if now - heard > silent:
                return None
            if not data:
                time.sleep(0.002)

    def ask(self, kind, *words):
        """The body of the answer. An order that got none is sent again with its number, and then the
        hypervisor does not carry it out a second time."""
        self.number = self.number % 255 + 1  # 0 is the number of a damaged frame
        line = frame(kind, self.number, struct.pack(f'<{len(words)}Q', *words))
        why, whole = 'no answer', False
        for _ in range(TRIES):
            answer = self._try(line, self.number, SILENT)
            # Bytes were lost. A driver in the guest may have switched the FIFO off since Hello.
            self.window = self.window if answer and answer[1] else 1
            if answer is None:
                if self.ear.taken:
                    whole = self.ear.taken == len(line)
                continue
            whole = False
            got, number, body = answer
            if got == kind | 0x80:
                self.last = time.monotonic()
                return checked(kind, body, self.cpus)
            why = body[1:].decode('ascii', 'replace')
            if number:
                self.last = time.monotonic()
                raise Refused(f'{NAMES[kind]}: {why}')
        raise (Deaf if whole else Nobody)(f'{NAMES[kind]}: {why}, {TRIES} times')

    def begin(self, wait, kind=HELLO):
        """Say Hello, or Resume, until somebody answers. The first byte of it is the knock."""
        self.wait, self.window = wait, 1
        end = time.monotonic() + wait
        while True:
            self.number = self.number % 255 + 1
            answer = self._try(frame(kind, self.number), self.number, KNOCK if not self.ear.taken else SILENT)
            if answer and answer[0] == kind | 0x80:
                break
            if time.monotonic() > end:
                raise Nobody(f'nobody has answered for {wait:g} s')
        self.version, self.window, self.cpus, self.hz, self.tsc, self.exits = struct.unpack('<6Q', checked(HELLO, answer[2]))
        self.last = time.monotonic()
        if self.version != VERSION:
            raise Refused(f'the hypervisor has version {self.version} of the orders, this program {VERSION}')
        self.on, self.kept = True, False

    def keep(self):
        if time.monotonic() - self.last > ALIVE:
            self.ask(STATE)

    def bye(self, seconds, how=0):
        """End the session, then send nothing and read the log for so long.
        `how`: KEEP leaves the sites armed, SILENCE ends the listening. Behind SILENCE nothing is left to be
        done, so that machine may be switched off at once, and the line goes with it.
        @return '', or for SILENCE what is missing although the order was carried out: its answer, or the line.
        Refused, ORDER ALONE, only for SILENCE: the session was over before, and that machine listens on."""
        self.kept = bool(how & KEEP)  # first: Ctrl+C can come when the order is carried out already
        log, tell, lost = bytearray(), self.ear.text, ''

        def text(data):
            log.extend(data)
            tell(data)

        self.ear.text = text
        try:
            self.ask(BYE, how)
        except (Nobody, Refused) as error:
            if how & SILENCE and re.search(rb'HV:IP:SESSION:OFF=BYE:[^\r\n]*:SILENT=0{15}1', log):
                lost = f'carried out, as the log says, but the answer was lost: {error}'
            elif how & SILENCE and isinstance(error, Deaf):  # what SILENCE asks for, if the first answer was lost
                lost = 'the answer was lost, but the whole order was taken, and since then nobody has listened'
            elif how & SILENCE or not isinstance(error, Refused) or 'ORDER ALONE' not in str(error):
                raise  # else the session is over, whoever has ended it, and that is all that was asked for
        finally:
            self.ear.text = tell
        self.on = False
        end = time.monotonic() + seconds
        try:
            while time.monotonic() < end:
                if not self._hear()[0]:
                    time.sleep(0.02)
        except Nobody as error:
            if not how & SILENCE:
                raise
            lost = lost or f'carried out, as the answer says, and then {error}'
        return lost

    def sleep(self, seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            self.keep()
            if not self._hear()[0]:
                time.sleep(0.02)


# ---- answers ----
# Bytes of a body: so many, and then any number of pieces of the second size.
FORMS = {HELLO: (48, 0), RESUME: (48, 0), BYE: (0, 0), STATE: (72, 0), PROCESSORS: (0, 8), PROCESSES: (8, 32),
         REGISTERS: (408, 0), ARM: (16, 0), DISARM: (16, 0), AGAIN: (16, 0), SITE: (40, 48), RECORD: (16, 208),
         WATCH: (8, 0), UNWATCH: (8, 0), WATCHING: (40, 72), TRACK: (8, 0), UNTRACK: (8, 0), TRACKING: (48 + 8 * len(SEEN), 0),
         CAUGHT: (8, 136), COPY: (PAGE, 0), OPENED: (8, 104), PART: (8 * len(TOLD), 0), FRAMES: (8 * len(TOLD), 0),
         PART_NOW: (8 * len(TOLD), 0), PART_LIST: (0, 40), PART_PAGE: (PAGE, 0), TRAP: (16, 0), UNTRAP: (16, 0),
         TRAP_AGAIN: (16, 0), TRAPS: (24, 112), CALLS: (16, 0), UNCALLS: (16, 0), CALLS_AGAIN: (16, 0),
         CALLED: (8 + 8 * len(CALLS_SEEN), 48)}


def row_words(cpus):
    """Words for each processor in the answer to PROCESSORS: ip_serial_row() in firmware/ip_order.h."""
    return 7 if 56 * (cpus or 0) <= PAGE else 3


def checked(kind, body, cpus=None):
    """The body, if an answer to this order can have its length. A good sum says only that it came as it
    was sent. @param cpus from the answer to Hello; None: not known."""
    least, piece = FORMS.get(kind, (0, 1))
    more = len(body) - least
    row = 8 * row_words(cpus)
    if (more and (more < 0 or not piece or more % piece) or
            kind == PROCESSORS and (len(body) != row * cpus if cpus else len(body) % row)):
        raise Refused(f'{NAMES.get(kind, kind)}: an answer of {len(body)} bytes')
    return body


def words(body):
    return struct.unpack(f'<{len(body) // 8}Q', body[:len(body) // 8 * 8])


def dump(address, data):
    for at in range(0, len(data), 16):
        row = data[at:at + 16]
        yield f'{address + at:016x}  {row.hex(" "):47}  ' + ''.join(chr(b) if 32 <= b < 127 else '.' for b in row)


Hit = collections.namedtuple('Hit', 'tsc rip rflags cr3 reg stack cpu state site cpl silent id')


def hit(body):
    """An IpDebugRecord, 208 bytes. `count` words of the stack could be read."""
    head = struct.unpack_from('<24Q', body)
    cpu, state, site, cpl, count, silent, ident = struct.unpack_from('<IiBBBBi', body, 192)
    return Hit(*head[:4], head[4:20], head[20:20 + count], cpu, state, site, cpl, silent, ident)


Run = collections.namedtuple('Run', 'number tsc process linear frame rip cs_base cr0 efer cs copy cpu why stored cpl marks hash opens since')
DEVICE = 5  # IpTrackWhy
KERNEL = 2  # of the marks: IpTrackKernel
MARKS = (1, 'frame passed on'), (KERNEL, 'ran at CPL 0 before')  # IpTrackMark


def runs(body):
    """The IpTrackRecords, 136 bytes each, in an answer to CAUGHT."""
    return [Run(*struct.unpack_from('<9Q3I4B32s2Q', body, at)) for at in range(8, len(body), 136)]


def run_line(r, since=None, hz=None):
    if r.why == DEVICE:  # nothing is known to have run there since, so there is no RIP and no mode
        return (f'run {r.number} {WHY[DEVICE]} address={f"{r.linear:#x}" if r.linear else "?"} frame={r.frame:#x} process={r.process:#x} '
                f'cpu={r.cpu} tsc={r.tsc}' + (f' at={(r.tsc - since) / hz:.6f}' if hz else '') + f' since={r.since} opens={r.opens} '
                f'copy={r.copy} {down_name(r.stored, STORED)} sha256={r.hash.hex()}' +
                ''.join(f' {name}' for bit, name in MARKS if r.marks & bit))
    bits = 64 if r.efer >> 10 & 1 and r.cs >> 9 & 1 else 32 if r.cs >> 10 & 1 else 16
    return (f'run {r.number} {down_name(r.why, WHY)} address={f"{r.linear:#x}" if r.linear else "?"} frame={r.frame:#x} rip={r.rip:#x} '
            f'process={r.process:#x} bits={bits} cpu={r.cpu} tsc={r.tsc}' + (f' at={(r.tsc - since) / hz:.6f}' if hz else '') +
            (f' cs={r.cs_base:#x}' if r.cs_base else '') + f' opens={r.opens} copy={r.copy} {down_name(r.stored, STORED)} '
            f'sha256={r.hash.hex()}')


Frame = collections.namedtuple('Frame', 'frame rip linear longest opens changed lost state flags device')
BLIND = 4  # IpTrackState
LEFT = 8  # of the flags: IpTrackLeft
BELOW = 4  # IpTrackBelow: what it has was seen to run at CPL 0 only


def frames(body):
    """The IpTrackFrames, 104 bytes each, in an answer to OPENED."""
    return [Frame(*struct.unpack_from('<4Q3IB2xB52xI', body, at)) for at in range(8, len(body), 104)]


def frame_line(f, hz=None):
    return (f'may have missed address={f"{f.linear:#x}" if f.linear else "?"} frame={f.frame:#x} rip={f.rip:#x} opens={f.opens} '
            f'changed={f.changed} longest={time_text(f.longest, hz)} device={f.device} lost={f.lost}' +
            (' cannot be copied' if f.state == BLIND else '') + (' not compared at the end' if f.flags & LEFT else ''))


def between_looks(seen, hz=None, on=False):
    """The limit of what is found of a device's writes, from the counts by their names. While tracking is on, a
    time that has not ended is not in them."""
    if seen['compared'] or seen['left']:
        copied, hashed = (time_text(seen[name], hz) if count or seen[name] else 'none compared'
                          for name, count in (('gap', seen['compared'] - seen['hashed']), ('gap_hashed', seen['hashed'])))
        yield (f'compared{" so far" if on else ""}: longest time between two looks at a page {copied} with a copy, {hashed} without one. '
               'What a device has written and replaced within that time can have run unseen')
    elif seen['frames']:
        yield 'compared: no page so far, so nobody knows whether a device has written into one that has run'


Trapped = collections.namedtuple('Trapped', TRAPPED)


def trapped(body):
    """The IpTrapTolds, 112 bytes each, in an answer to TRAPS."""
    return [Trapped(*struct.unpack_from('<14Q', body, at)) for at in range(24, len(body), 112)]


def trap_line(t):
    return (f'trap site={t.number} id={t.id} address={t.address:#x} frame={f"{t.frame:#x}" if t.frame else "none"} cpl={t.cpl} '
            f'hits={t.hits} interrupted={t.interrupted} records={t.made} of {t.most} visits={t.visits} resumed={t.resumed} '
            f'waits={t.waits} silent={t.silent}' + (' paused' if t.hot else '' if t.frame else ' waits until its page runs') +
            (f': {BEHIND}' if t.silent else ''))


Place = collections.namedtuple('Place', 'function back count first last library')


def call_places(body):
    """The IpCallPlaces in an answer to CALLED, 40 bytes each, and behind each a word: does its return address lie in a library?"""
    return [Place(*struct.unpack_from('<6Q', body, at)) for at in range(FORMS[CALLED][0], len(body), FORMS[CALLED][1])]


def moment(tsc, since=None, hz=None):
    return f'{(tsc - since) / hz:.6f}' if hz else f'{tsc}'


def calls_line(seen, since=None, hz=None):
    """The first line of `calls`. A view that does not count says until when it did."""
    s = dict(zip(CALLS_SEEN, seen))
    if not s['number']:
        return 'calls nothing so far'
    state = down_name(s['state'], CALLS_STATE)
    until = '' if state == 'on' else f': counted until {moment(s["stopped"], since, hz)}, and nothing since.'
    return (f'calls {state}{until} id={s["number"]} libraries={s["ranges"]} places={s["places"]} calls={s["calls"]} '
            f'unplaced={s["unplaced"]} returns={s["returns"]} began={moment(s["began"], since, hz)} pauses={s["pauses"]} '
            f'missed={time_text(s["missed"], hz)} share={s["share"] / 1000:.3f} least={s["least"]}')


def place_line(p, mark='', since=None, hz=None):
    return (f'call function={p.function:#x} back={f"{p.back:#x}" if p.back else "?"} count={p.count} '
            f'first={moment(p.first, since, hz)} last={moment(p.last, since, hz)}'
            f'{" the return address lies in a library" if p.library else mark}')


CALL_MOST = 7  # bytes of a near CALL without its prefixes


def call_in_front(code):
    """Do these bytes end with a near CALL of 32-bit or 64-bit code? That is E8 with four bytes, or FF /2 (AMD APM vol. 3,
    24594 Rev. 3.39, physical p. 1463) as long as its ModRM and SIB bytes make it (pp. 1349-1350).
    @return None: no, but CALL_MOST bytes would be needed to say so."""
    if len(code) >= 5 and code[-5] == 0xE8:
        return True
    for size in range(2, min(len(code), CALL_MOST) + 1):
        first, modrm, sib = (code[-size:] + b'\0')[:3]
        mod, rm = modrm >> 6, modrm & 7
        if first != 0xFF or modrm >> 3 & 7 != 2:
            continue
        has_sib = mod != 3 and rm == 4
        far = mod == 2 or mod == 0 and (sib & 7 if has_sib else rm) == 5
        if size == 2 + has_sib + (4 if far else mod == 1):
            return True
    return False if len(code) >= CALL_MOST else None


Page = collections.namedtuple('Page', 'linear frame entry pages copy what rights shift changing')


def pages(body):
    """The IpCopyRecords, 40 bytes each, in an answer to PART_LIST."""
    return [Page(*struct.unpack_from('<4QI4B', body, at)) for at in range(0, len(body), 40)]


def page_line(r):
    rights = ''.join(name if r.rights & bit else '-' for bit, name in ((1, 'w'), (4, 'x'), (2, 'u')))
    return (f'page {down_name(r.what, WHAT)} address={r.linear:#x} frame={r.frame:#x} entry={r.entry:#x} pages={r.pages} '
            f'size={1 << r.shift:#x} rights={rights} copy={r.copy} changing={r.changing}')


def part_line(told, hz=None):
    t = dict(zip(TOLD, told))
    moved = 'unknown' if t['moved'] == UNKNOWN else t['moved']
    return (f'part number={t["number"]} {down_name(t["end"], PART_END)} process={t["process"]:#x} from={t["from"]:#x} to={t["to"]:#x} '
            f'next={t["next"]:#x} records={t["records"]} kept={t["kept"]} zero={t["zero"]} absent={t["absent"]} refused={t["refused"]} '
            f'compared={t["compared"]} changing={t["changing"]} moved={moved} tsc={t["tsc"]} closing={time_text(t["closing"], hz)} '
            f'hold={time_text(t["hold"], hz)}')


def part_path(folder, n, end='txt'):
    return os.path.join(folder, f'part-{n}.{end}')


def read_part(folder, n):
    """@return its first line, the numbers of its IpCopyTold by their names, [(name of WHAT, address, pages, copy, changing)]."""
    try:
        with open(part_path(folder, n), encoding='ascii') as file:
            text = file.read()
        asked, head, *rest = text.splitlines()
        told = {name: int(value, 0) for name, value in (word.split('=') for word in head.split())}
        rows = []
        for line in rest:
            _, what, *some = line.split()
            row = dict(word.split('=') for word in some)
            if list(row) != PAGE_LINE:
                raise ValueError(line)
            rows.append((what, *(int(row[name], 0) for name in ('address', 'pages', 'copy', 'changing'))))
        copies = [copy for *_, copy, _ in rows if copy]  # the store has them in the order of the list
        if list(told) != TOLD or len(rows) != told['records'] or not text.endswith('\n') or \
                len(copies) != told['kept'] or copies != list(range(1, len(copies) + 1)) or \
                sum(changing for *_, changing in rows) != told['changing']:
            raise ValueError(head)
    except ValueError:
        raise Refused(f'{part_path(folder, n)} is not a whole list of this program: take a new folder') from None
    return asked, told, rows


def pages_there(folder, n, told):
    """@return how many pages of a part its file has."""
    path = part_path(folder, n, 'bin')
    got = os.path.getsize(path) // PAGE
    if got > told['kept']:
        raise Refused(f'{path} has {got} pages, and its list {told["kept"]}: take a new folder')
    return got


def same_process(n):
    return (f'part {n}: nobody can tell that it is still the same process, as another copy was made since part {n - 1}, or that machine '
            'has started anew')


def list_path(folder, ident, every):
    """The name for the list of these records. A file with a record that is not among them stays: the IDs begin
    at 1 again when that machine starts anew, and with --last old records go."""
    def record(line):  # without the time in this session, and the file
        return ' '.join(word for word in line.partition(' file=')[0].split() if not word.startswith('at='))

    mine = {record(run_line(r)) for r in every}
    for n in itertools.count(1):
        path = os.path.join(folder, f'caught-{ident}{f"-{n}" if n > 1 else ""}.txt')
        try:
            with open(path, encoding='ascii', errors='replace') as file:
                if {record(line) for line in file} <= mine:
                    return path
        except FileNotFoundError:
            return path


def time_text(ticks, hz):
    return f'{ticks / hz * 1000:.3f}ms' if hz else f'{ticks} ticks'


def down_name(down, names=DOWN):
    return names[down] if down < len(names) else str(down)


def not_up(body):
    """{site: why} from an answer to RECORD. A site that was never armed is not in it."""
    return {site: down_name(down) for site, down in enumerate(body[8:16]) if down}


def show(kind, body, address=0, since=None, hz=None, window=1, cpus=None):
    """The lines for an answer. @param window from the answer to Hello: 0 with packets, else 1 at least.
    @param cpus from there too; None: not known."""
    if kind == REFUSED:
        yield f'refused {NAMES.get(body[0], body[0]) if body else "?"}: {body[1:].decode("ascii", "replace")}'
        return
    kind &= 0x7F
    w = words(body)
    if kind in (PHYSICAL, MEMORY, COPY, PART_PAGE):
        yield from dump(address, body)
    elif kind in (HELLO, RESUME):
        yield f'{NAMES[kind]} version={w[0]} window={w[1]} processors={w[2]} hz={w[3]} tsc={w[4]} exits={w[5]}'
    elif kind == STATE:
        yield 'state ' + ' '.join(f'{name}={value}' for name, value in zip(COUNTS + (BYTES if window else PACKETS), w))
    elif kind == PROCESSORS:
        row = row_words(cpus)
        if row == 3:
            yield f'processors: out= and held= are left out, for {cpus} processors they do not fit into one answer'
        for i in range(0, len(w), row):
            ident, state, exits, *longest = w[i:i + row]
            line = f'processor {i // row} id={ident} state={STATES[state] if state < len(STATES) else state} exits={exits}'
            for name, ticks, code in zip(('out', 'held'), longest[::2], longest[1::2]):
                line += f' {name}={time_text(ticks, hz)} {name}_exit={code:x}' if ticks else f' {name}=none'
            yield line
    elif kind == REGISTERS:
        yield f'exit={w[0]:x} tsc={w[1]} cpl={w[2]}'
        named = [f'{name}={value:016x}' for name, value in zip(GENERAL + OTHERS, w[3:28])]
        for i in range(0, len(named), 4):
            yield ' '.join(named[i:i + 4])
        for i, name in enumerate(SEGMENTS):
            low, base = w[28 + 2 * i:30 + 2 * i]
            yield f'{name} selector={low & 0xffff:04x} attributes={low >> 16 & 0xffff:04x} limit={low >> 32:08x} base={base:016x}'
        yield f'kernelgsbase={w[48]:016x} lstar={w[49]:016x} cstar={w[50]:016x}'
    elif kind == PROCESSES:
        for process, first, last, times, _ in sorted(processes(body), key=lambda p: -p[4]):
            yield f'process {process:#x} first={first:#x} last={last:#x} times={times}'
        if w[0]:
            yield f'processes replaced={w[0]}'
    elif kind in (ARM, DISARM, AGAIN, TRAP, UNTRAP, TRAP_AGAIN):
        yield f'{NAMES[kind]} site={w[0]} id={w[1]}'
    elif kind in (CALLS, UNCALLS, CALLS_AGAIN):
        yield f'{NAMES[kind]} id={w[0]} libraries={w[1]}'
    elif kind == CALLED:
        yield calls_line(w[1:], since, hz)
        for p in call_places(body):
            yield place_line(p, '', since, hz)
    elif kind == SITE:
        yield (f'site {down_name(w[0])} id={w[1]} process={w[2]:#x} address={w[3]:#x} cpl={w[4] & ~VIEW} hits={sum(w[6::6])}'
               + (' view' if w[4] & VIEW else ''))
        for i in range(5, len(w), 6):
            yield (f'  processor {i // 6} held={w[i]} hits={w[i + 1]} interrupted={w[i + 2]} foreign={w[i + 3]} waits={w[i + 4]} '
                   f'kicked={w[i + 5]}')
    elif kind == RECORD and len(body) > 16:
        r = hit(body[16:])
        when = f' at={(r.tsc - since) / hz:.6f}' if hz else ''
        flags = ''.join(f' {name}' for bit, name in ((1, 'interrupted'), (2, 'guest-first')) if r.state & bit)
        flags += f' silent: {BEHIND}' if r.silent else ''
        yield (f'record site={r.site} id={r.id} cpu={r.cpu} tsc={r.tsc}{when} rip={r.rip:#x} cr3={r.cr3:#x} cpl={r.cpl} '
               f'rflags={r.rflags:#x} lost={w[0]}{flags}')
        yield '  ' + ' '.join(f'{name}={value:x}' for name, value in zip(GENERAL, r.reg))
        yield '  stack ' + ' '.join(f'{value:x}' for value in r.stack)
    elif kind == RECORD:
        yield f'record none lost={w[0]}' + ''.join(f', site {site} is not up: {why}' for site, why in not_up(body).items())
    elif kind in (WATCH, UNWATCH, TRACK, UNTRACK):
        yield f'{NAMES[kind]} id={w[0]}'
    elif kind == TRACKING and not w[0]:
        yield 'tracking nothing so far'
    elif kind == TRACKING:
        yield (f'tracking {down_name(w[2], ENDED)} id={w[0]} keeps={"last" if w[3] == KEEP_LAST else "first"} pages={w[4]} open={w[5]} ' +
               ' '.join(f'{name}={time_text(value, hz) if name in TICKS else value}' for name, value in zip(SEEN, w[6:])))
        yield from between_looks(dict(zip(SEEN, w[6:])), hz, w[1])
    elif kind == CAUGHT:
        for r in runs(body):
            yield run_line(r, since, hz)
    elif kind == OPENED:
        for f in frames(body):
            yield frame_line(f, hz)
    elif kind == TRAPS:
        for t in trapped(body):
            yield trap_line(t)
    elif kind in (PART, FRAMES, PART_NOW):
        yield part_line(w, hz)
    elif kind == PART_LIST:
        for r in pages(body):
            yield page_line(r)
    elif kind == WATCHING and not w[0]:
        yield 'watching nothing so far'
    elif kind == WATCHING:
        yield (f'watching {down_name(w[1], OVER)} id={w[0]} process={w[2]:#x} second={w[3]:#x} pages={w[4]} in={sum(w[6::9])} '
               f'out={sum(w[10::9])} outside={sum(w[9::9])} stray={sum(w[12::9])} early={sum(w[13::9])}')
        for i in range(5, len(w), 9):
            yield (f'  processor {i // 9} inside={w[i]} in={w[i + 1]} user={w[i + 2]} delivery={w[i + 3]} outside={w[i + 4]} '
                   f'out={w[i + 5]} same={w[i + 6]} stray={w[i + 7]} early={w[i + 8]}')
    else:
        yield NAMES.get(kind, str(kind))


def processes(body):
    return [struct.unpack_from('<QQQII', body, at) for at in range(8, len(body) - 31, 32)]


# ---- the analyst's copy of a program ----
class Program:
    """A PE32+ file: its code, to find it in a process, and its exports."""

    def __init__(self, data):
        try:
            pe = struct.unpack_from('<I', data, 0x3C)[0]
            sections, optional = struct.unpack_from('<H', data, pe + 6)[0], struct.unpack_from('<H', data, pe + 20)[0]
            if data[pe:pe + 4] != b'PE\0\0' or struct.unpack_from('<H', data, pe + 24)[0] != 0x20B:
                raise Refused('not a 64-bit program')
            table = struct.unpack_from('<I', data, pe + 24 + 112)[0]
            self.sections = []
            for i in range(sections):
                rva, raw, at = struct.unpack_from('<3I', data, pe + 24 + optional + 40 * i + 12)
                flags = struct.unpack_from('<I', data, pe + 24 + optional + 40 * i + 36)[0]
                self.sections.append((rva, data[at:at + raw], bool(flags >> 29 & 1)))
            self.exports = self._exports(table) if table else {}
        except struct.error:
            raise Refused('the program is cut off') from None

    def _at(self, rva, size=None):
        for start, data, _ in self.sections:
            if start <= rva < start + len(data):
                return data[rva - start:][:size]
        raise Refused(f'the program has nothing at {rva:#x}')

    def _exports(self, table):
        count, functions, names, ordinals = struct.unpack_from('<4I', self._at(table), 24)
        found = {}
        for i in range(count):
            text = self._at(struct.unpack('<I', self._at(names + 4 * i, 4))[0]).split(b'\0', 1)[0].decode('ascii', 'replace')
            index = struct.unpack('<H', self._at(ordinals + 2 * i, 2))[0]
            found[text] = struct.unpack('<I', self._at(functions + 4 * index, 4))[0]
        return found

    def base(self, address, code):
        """Where the program begins if `code` is what a process has at `address`; None: it is not in it,
        or in more than one place."""
        found = {address - start - at for start, data, runs in self.sections if runs for at in places(data, code)}
        found = {base for base in found if not base & 0xFFFF}
        return found.pop() if len(found) == 1 else None


def places(data, code):
    at = data.find(code)
    while at >= 0:
        yield at
        at = data.find(code, at + 1)


# ---- commands ----
class Analyst:
    def __init__(self, session, out=print):
        self.s, self.out = session, out
        self.programs = {}  # name: (Program, process, base)
        self.sites = {}  # armed in this session, with their IDs
        self.viewed = set()  # those of them that are for the watched process only
        self.watched = None  # the ID of the watch that this session has begun
        self.tracked = None  # and of the tracking
        self.renewed = 0  # so many sessions have ended by themselves

    def renew(self):
        """The session has ended by itself. Begin another one."""
        self.sites.clear()
        self.viewed.clear()
        self.watched = self.tracked = None
        self.s.begin(self.s.wait)
        self.renewed += 1
        self.out(f'session again exits={self.s.exits}: the one before had ended by itself. This PC or the line stood still for 20 s, or '
                 'that machine has started anew. Its sites and its watch are gone')

    def ask(self, kind, *order):
        """The answer to an order that needs nothing of its session, in another one if this one has ended: the
        hypervisor has not carried it out then."""
        for left in reversed(range(TRIES)):
            try:
                return self.s.ask(kind, *order)
            except Refused as error:
                if 'ORDER ALONE' not in str(error) or not left:
                    raise
            self.renew()

    def show(self, kind, *order, address=0):
        if kind == DISARM:  # also a paused one, for which the hypervisor refuses it
            self.forget(order[0])
        body = self.s.ask(kind, *order)
        if kind in (ARM, AGAIN):
            site, ident = words(body)
            self.sites[site] = ident
            if kind == ARM:
                (self.viewed.add if order[2] & VIEW else self.viewed.discard)(site)
        elif kind == WATCH:
            self.watched, = words(body)
        elif kind == UNWATCH:  # its sites went down with it, as ordered. Refused: somebody else has ended it, and
            self.watched = self.tracked = None  # `records` tells what became of them
            self.forget(*self.viewed)
        elif kind == TRACK:
            self.tracked, = words(body)
        elif kind == UNTRACK:
            self.tracked = None
        for line in show(kind, body, address, self.s.tsc, self.s.hz, self.s.window, self.s.cpus):
            self.out(line)
        if kind == STATE and self.s.dropped:
            self.out('state here ' + ' '.join(f'{name.replace(" ", "_")}={count}' for name, count in self.s.dropped.items()))

    def forget(self, *sites):
        for site in sites:
            self.sites.pop(site, None)
            self.viewed.discard(site)

    def number(self, text):
        for mark in '!+':
            name, found, rest = text.partition(mark)
            if found and name in self.programs:
                program, _, base = self.programs[name]
                if mark == '+':
                    return base + int(rest, 0)
                if rest not in program.exports:
                    raise Refused(f'{name} exports no {rest}')
                return base + program.exports[rest]
        try:
            return int(text, 0)
        except ValueError:
            raise Refused(f'not a number, nor a program that was found: {text}') from None

    def process(self, text):
        return self.programs[text][1] if text in self.programs else self.number(text)

    def find(self, path, seconds='60'):
        try:
            with open(path, 'rb') as file:
                program = Program(file.read())
        except OSError as error:
            raise Refused(f'find: {error}') from None
        compared = set()  # only for this command: another process can get the CR3 of one that has ended
        end = time.monotonic() + float(seconds)
        while True:
            found = {}  # the one met last comes first
            for process, first, last, _, _ in sorted(processes(self.s.ask(PROCESSES)), key=lambda p: -p[4]):
                for rip in {first, last}:
                    at = rip & ~63  # one short answer, and never across a page
                    if process in found or (process, at) in compared:
                        continue
                    try:
                        code = self.s.ask(MEMORY, process, at, 64)
                    except Refused:
                        continue  # the page is gone; it may come back
                    compared.add((process, at))
                    base = program.base(at, code)
                    if base is not None:
                        found[process] = base
            if found:
                name = os.path.basename(path)
                (process, base), *others = found.items()
                self.programs[name] = program, process, base
                self.out(f'found {name} process={process:#x} base={base:#x}')
                for process, base in others:
                    self.out(f'also {name} process={process:#x} base={base:#x}')
                return
            if time.monotonic() > end:
                raise Refused(f'find: no process was met in {path}')
            self.s.sleep(0.5)

    def records(self, seconds='0'):
        """A site that is not up any more is told at once, and Refused behind the last record: the program
        may have passed it since. Behind the end it takes no more records than can have waited there: a site
        can be hit faster than the line carries them."""
        end, told, left = time.monotonic() + float(seconds), {}, WAITING
        while True:
            late = time.monotonic() >= end
            body = self.s.ask(RECORD)
            got = len(body) > 16
            if got:
                left -= late
                for line in show(RECORD, body, 0, self.s.tsc, self.s.hz):
                    self.out(line)
            for site, why in not_up(body).items():
                if site in self.sites and site not in told:
                    told[site] = f'site {site} is not up: {why}'
                    self.out(told[site])
            if got and left:
                continue
            if got or late or told and len(told) == len(self.sites):
                self.out(f'records end lost={words(body)[0]}' + (', and more may wait' if got else ''))
                if told:
                    raise Refused('records: ' + '; '.join(told.values()))
                return
            self.s.sleep(0.2)

    def leave(self, *rest):
        """Nobody has a session for that time. The programs stay found, and with --keep the sites armed and
        the process watched, unless they are not there any more: Refused."""
        keep = rest[0] == '--keep'
        seconds, = rest[keep:]
        self.s.bye(float(seconds), KEEP if keep else 0)
        if not keep:
            self.sites.clear()
            self.viewed.clear()
            self.watched = self.tracked = None
        self.s.begin(self.s.wait, RESUME if keep else HELLO)
        self.out(f'session again exits={self.s.exits}')
        gone = []
        for site, ident in self.sites.items():
            down, now = words(self.s.ask(SITE, site))[:2]
            if now != ident or down_name(down) == 'session':  # the Hello of somebody else leaves the ID
                gone.append(site)
        self.forget(*gone)
        lost = [f'site {", ".join(map(str, gone))}'] if gone else []
        if self.watched:
            now, over = words(self.s.ask(WATCHING))[:2]
            if now != self.watched or over:
                lost.append(f'the watch, {down_name(over, OVER)}' if now == self.watched else 'the watch')
                self.watched = None
        by_itself = lost in ([], [f'the watch, {OVER[2]}'])
        if self.tracked:
            now, on, over = words(self.s.ask(TRACKING))[:3]
            if now != self.tracked or not on:
                lost.append(f'the tracking, {down_name(over, ENDED)}' if now == self.tracked else 'the tracking')
                by_itself = by_itself and not gone and now == self.tracked
                self.tracked = None
        if lost:
            why = '' if by_itself else '. That machine has started anew, or somebody else had a session'
            raise Refused(f'leave: gone: {" and ".join(lost)}{why}')

    def quiet(self):
        if not words(self.s.ask(STATE))[0]:  # without a session the order is refused, and the listening goes on
            self.renew()
        self.out('quiet: from now on the hypervisor hears a knock only at an exit that comes anyway, and a quiet Windows makes next to '
                 'none, so to come back let this program knock until it is heard, at the latest when that machine starts anew')
        try:
            lost = self.silence()
        except Nobody as error:
            raise Nobody(f'quiet: nothing shows that it was carried out, so take it that that machine still listens: {error}') from None
        if lost:
            self.out(f'quiet: {lost}')

    def silence(self):
        """Bye with SILENCE, in another session if this one was over before it came. @return as Session.bye()."""
        for n in range(TRIES):
            if n:
                self.renew()
            try:
                return self.s.bye(LAST, SILENCE)
            except Refused as error:
                if 'ORDER ALONE' not in str(error):
                    raise
        raise Nobody(f'the session was over before the order came, {TRIES} times')

    def arm(self, *rest):
        view = rest[0] == '--view'
        rest = rest[view:]
        if not 1 <= len(rest) <= 3:
            raise Refused('arm: [--view] ADDRESS [PROCESS [CPL]]')
        address, process, cpl = rest + (None, '3')[len(rest) - 1:]
        if process is None:
            process = address.split('!')[0].split('+')[0]
            if process not in self.programs:
                raise Refused('arm: which process?')
        self.show(ARM, self.process(process), self.number(address), int(cpl, 0) | (VIEW if view else 0))

    def trap(self, *rest):
        records = TRAP_RECORDS
        if rest[0] == '--records':
            records, rest = int(rest[1], 0) if len(rest) > 1 else 0, rest[2:]
        if not 1 <= len(rest) <= 2:
            raise Refused('trap: [--records N] ADDRESS [CPL]')
        address, cpl = rest + ('3',)[len(rest) - 1:]
        self.show(TRAP, self.number(address), int(cpl, 0), records)

    def again(self, site):
        number = int(site, 0)
        self.show(TRAP_AGAIN if number >= TRAP_FIRST else AGAIN, number)

    def traps(self):
        at = count = 0
        while True:
            body = self.s.ask(TRAPS, at)
            at, over, gone = words(body[:24])
            for t in trapped(body):
                self.out(trap_line(t))
                count += 1
            if not at:
                break
        if not count and not over:
            self.out('traps nothing so far')
        else:
            self.out(f'traps {down_name(over, TRAP_ENDED)} sites={count}' + (f' ended={gone}' if over == 2 else ''))

    def calls(self, *rest):
        if rest == ('again',):
            self.show(CALLS_AGAIN)
        elif len(rest) == 2:
            self.show(CALLS, *map(self.number, rest))
        elif rest:
            raise Refused('calls: [FROM TO], or again')
        else:
            self.called()

    def called(self):
        """The counts, each with what lies in front of its return address now. Behind the end of the view another process can be watched,
        and the answer does not say whose the counts are: then nobody looks."""
        at, view, process, marks = 0, None, None, {0: ' the top of the stack could not be read, or is 0'}
        while True:
            body = self.s.ask(CALLED, at)
            at, *seen = words(body[:FORMS[CALLED][0]])
            if view is None:
                view = seen[0]
                self.out(calls_line(seen, self.s.tsc, self.s.hz))
                if down_name(seen[1], CALLS_STATE) in ('on', 'PAUSED'):
                    process = words(self.s.ask(WATCHING))[2]
            elif view != seen[0]:
                raise Refused('calls: another view has begun, and the counts of the one before are gone')
            for p in call_places(body):
                if p.back not in marks and not p.library:
                    found = None if process is None else call_in_front(self.in_front(process, p.back))
                    marks[p.back] = (' not looked for a CALL in front of the return address: the view is over' if process is None
                                     else '' if found else ' the memory in front of the return address could not be read' if found is None
                                     else ' no CALL in front of the return address')
                self.out(place_line(p, marks.get(p.back, ''), self.s.tsc, self.s.hz))
            if not at:
                return

    def in_front(self, process, address):
        """The bytes in front of an address of the process, CALL_MOST or as many as can be read up to there."""
        code = b''
        if not process or address < PAGE:  # the watch is over; or no program has code there
            return code
        page = address - 1 & ~(PAGE - 1)
        for low, high in ((max(address - CALL_MOST, page), address), (address - CALL_MOST, page)):
            if low >= high:
                break
            try:
                code = self.s.ask(MEMORY, process, low, high - low) + code
            except Refused as error:
                if 'ORDER ALONE' in str(error):
                    raise
                break
        return code

    def watch(self, process, second='0'):
        self.show(WATCH, self.process(process), self.number(second))

    def track(self, last=None):
        if last not in (None, '--last'):
            raise Refused('track: [--last]')
        self.show(TRACK, KEEP_LAST if last else KEEP_FIRST)
        self.out('track: from now on each processor leaves the program at its interrupts, to look for what devices have written. The '
                 'program can notice that in its own timing')

    def tracking(self):
        self.show(TRACKING)
        for f in self.missed():
            self.out(frame_line(f, self.s.hz))

    def missed(self):
        """The pages of which something can have run that the store does not show."""
        at = 0
        while True:
            body = self.s.ask(OPENED, at)
            yield from frames(body)
            at, = words(body[:8])
            if not at:
                return

    def runs(self, state, number=1):
        """The records that the store has now, from this number on. It ends also if the process makes them
        faster than the line carries them.
        @param state the answer to TRACKING."""
        while number <= state[6]:
            body = self.s.ask(CAUGHT, number)
            if words(body[:8])[0] != state[0]:
                raise Refused('another tracking has begun, and the records of the one before are gone')
            some = runs(body)
            if not some:
                return
            yield from some
            number = some[-1].number + 1

    def caught(self, number='1'):
        count, first = 0, int(number, 0)
        for r in self.runs(words(self.s.ask(TRACKING)), first):
            self.out(run_line(r, self.s.tsc, self.s.hz))
            count += 1
        self.out(f'caught records={count}')

    def save(self, folder, *rest):
        seconds, *rest = rest if rest and '..' not in rest[0] else ('300', *rest)
        ranges = [(self.number(low), self.number(high)) for low, _, high in (text.partition('..') for text in rest)]
        end = time.monotonic() + float(seconds)
        state = words(self.s.ask(TRACKING))
        if not state[0]:
            raise Refused('save: nothing was tracked so far')
        every = list(self.runs(state))
        made = max([state[6], *(r.number for r in every)])  # the process goes on while the list is read

        def asked(linear):  # 0: not known, so it can be one of them
            return not ranges or not linear or any(low <= linear < high for low, high in ranges)

        # A page has the address of its last run, also of one at CPL 0 or by another mapping. So what a device wrote goes by the
        # frame as well, and an address that only CPL 0 has used leaves nothing out.
        near = {r.frame for r in every if asked(r.linear)}
        wanted = [r for r in every if asked(r.linear) or r.why == DEVICE and (r.frame in near or r.marks & KERNEL)]
        missing = collections.Counter()
        files = {}  # by hash: the name, or why there is none
        os.makedirs(folder, exist_ok=True)
        for r in sorted(wanted, key=lambda r: (WHY[1] == down_name(r.why, WHY), r.number)):
            # A content whose copy was overwritten can have a later one.
            if not files.get(r.hash.hex(), '').endswith('.bin'):
                files[r.hash.hex()] = self.take(r, folder, end)
        path = list_path(folder, state[0], every)
        with open(path, 'w', encoding='ascii') as file:
            for r in every:
                name = files.get(r.hash.hex(), 'not asked for')
                file.write(f'{run_line(r, self.s.tsc, self.s.hz)} file={name}\n')
        for r in wanted:
            if not files[r.hash.hex()].endswith('.bin'):
                missing[files[r.hash.hex()]] += 1
                self.out(f'missing {files[r.hash.hex()]}: {run_line(r, self.s.tsc, self.s.hz)}')
        missing['no longer or never in the store'] = made - len(every)
        self.out(f'saved records={len(wanted)} of={made} files={sum(name.endswith(".bin") for name in files.values())} '
                 f'list={os.path.basename(path)} folder={folder}')
        state = self.still(state)  # it can have gone on, or ended, since
        seen = dict(zip(SEEN, state[6:]))
        missing['left out, as what comes into open pages or from devices has half of the store'] = seen['skipped']
        for f in self.missed():
            if asked(f.linear) or f.frame in near or f.flags & BELOW:
                self.out(frame_line(f, self.s.hz))
        if seen['records'] > made:
            self.out(f'saved without the {seen["records"] - made} records made meanwhile: they are for the next `save`')
        if seen['opened']:
            self.out(f'saved opened={seen["opened"]} changed={seen["changed"]}: a content can have been missed while one of these pages was open')
        if seen['kernel']:
            self.out(f'saved kernel={seen["kernel"]}: runs at CPL 0, which are counted and not copied')
        if seen['device']:
            self.out(f'saved device={seen["device"]}: a device, or the firmware (SMM), wrote into pages that had run, and what it brought '
                     'can have run before it was found')
        for line in between_looks(seen, self.s.hz, state[1]):
            self.out(line)
        told = [f'{count} records {why}' for why, count in missing.items() if count]
        if seen['blind']:
            told.append(f'{seen["blind"]} pages that cannot be copied')
        if seen['left']:
            told.append(f'{seen["left"]} pages that were not compared at the end, as the time for it was over')
        if seen['gone']:
            told.append(f'{seen["gone"]} pages that had run and could not be read any more')
        if state[2] not in (0, ENDED.index('order'), ENDED.index('watch ended')):
            told.append(f'all behind its end: {down_name(state[2], ENDED)}')
        if told:
            raise Refused(f'save: missing: {"; ".join(told)}')

    def still(self, state):
        """@return the answer to TRACKING now, if it is about the same one."""
        now = words(self.s.ask(TRACKING))
        if now[0] != state[0]:
            raise Refused(f'save: another tracking has begun. What the list of tracking {state[0]} does not have is gone')
        return now

    def take(self, r, folder, end):
        """One copy into its file. @return the name, or why there is none."""
        name = f'{r.hash.hex()}.bin'
        path = os.path.join(folder, name)
        if os.path.exists(path):
            with open(path, 'rb') as file:
                if hashlib.sha256(file.read()).digest() == r.hash:
                    return name
        if not r.copy:
            return 'without room in the store'
        if time.monotonic() > end:
            return 'not taken in time'
        try:
            page = self.s.ask(COPY, r.copy)
        except Refused as error:
            if 'TRACK NO COPY' not in str(error):
                raise
            return 'overwritten in the store'
        if hashlib.sha256(page).digest() != r.hash:  # nothing should come to this
            return 'with another content than its hash'
        with open(path, 'wb') as file:
            file.write(page)
        return name

    def span(self, text):
        """@return the two numbers of FROM..TO, or None if it begins with no number: ..\\out has two points as well."""
        first, points, last = text.partition('..')
        if not points:
            return None
        try:
            low = self.number(first)
        except Refused:
            return None
        return low, self.number(last)

    def copy(self, process, *rest):
        low = high = 0
        span = self.span(rest[0])
        if span:
            rest = rest[1:]
        # A range in the place of the folder would order all that a program can have.
        if not 1 <= len(rest) <= 2 or self.span(rest[0]):
            raise Refused('copy: PROCESS [FROM..TO] FOLDER [SECONDS], and a range is no FOLDER')
        if span:
            low, high = span[0] & -PAGE, (span[1] + PAGE - 1 & -PAGE) % 2**64
            if not 0 <= span[0] < span[1] <= 2**64 or low == high:  # both 0 would order all that a program can have
                raise Refused('copy: FROM..TO is empty, or not in one half of the addresses')
        self.parts(PART, self.process(process), low, high, *rest)

    def frames(self, address, count, folder, seconds=None):
        low = self.number(address)
        self.parts(FRAMES, 0, low, low + int(count, 0) * PAGE, folder, seconds)

    def parts(self, kind, process, low, high, folder, seconds=None):
        """Copy one part after the other, and go on with what the folder has.
        @param high 0 with `low` 0: all that a program can have."""
        end = time.monotonic() + float(seconds) if seconds else None
        asked = f'copy process={process:#x} asked={low:#x}..{high:#x}'
        os.makedirs(folder, exist_ok=True)
        n = 0
        while os.path.exists(part_path(folder, n + 1)):
            n += 1
            if read_part(folder, n)[0] != asked:
                raise Refused(f'{folder} has another copy, of {read_part(folder, n)[0][5:]}: take a new folder')
        if n:
            self.out(f'goes on with part {n} of {folder}')
        at, to = low, high
        while True:
            if n:
                _, told, rows = read_part(folder, n)
                if n > 1 and told['moved'] not in (0, UNKNOWN):
                    raise Refused(f'copy: {told["moved"]} entries of the top page table lead elsewhere since part {n - 1}: the process has '
                                  f'most likely ended, and part {n} is of another one. The parts before it are good')
                got = self.fetch(folder, n, told, end)
                at, to = told['next'], told['to']
                if got < told['kept']:
                    at = next(address for _, address, _, copy, _ in rows if copy == got + 1)
                    self.out(f'part {n} has only {got} of {told["kept"]} pages: that machine has made another copy since, or has started '
                             f'anew. The rest comes from another moment, in part {n + 1}')
                elif told['end'] == PART_END.index('done'):
                    break
            order = (process, at, to) if kind == PART else (at, (to - at) // PAGE)
            # `moved` counts since the copy before, whoever has ordered that. It has to be the last part.
            before = told['number'] if n and kind == PART and self.stored(told) else None
            now = dict(zip(TOLD, self.hold(kind, *order)))
            if n and not now['moved'] and now['number'] - 1 != before:
                now['moved'] = UNKNOWN
            n += 1
            self.out(f'{part_line(now.values(), self.s.hz)} file={os.path.basename(part_path(folder, n))}')
            if now['records'] < sum(now[name] for name in WHAT[1:]):
                self.out(f'part {n}: records= counts lines of the list, the others pages. Neighbours that are absent or refused and have the '
                         'same entry share a line')
            if n > 1 and kind == PART and now['moved'] == UNKNOWN:
                self.out(same_process(n))
            self.list_part(folder, n, asked, now)
        self.copied(folder, n)

    def hold(self, kind, *order):
        """Order a copy, again and again while that machine has to run first."""
        end = time.monotonic() + PAUSE
        while True:
            try:
                return words(self.ask(kind, *order))
            except Refused as error:
                if 'COPY TOO SOON' not in str(error) or time.monotonic() > end:
                    raise
            time.sleep(0.01)

    def stored(self, told):
        """Does that machine still have this part? The numbers begin anew with it."""
        now = dict(zip(TOLD, words(self.ask(PART_NOW))))
        return (now['number'], now['tsc']) == (told['number'], told['tsc'])

    def of_part(self, told, kind, at):
        """The answer with record or page `at` of a part; None: that machine has another copy by now."""
        before = self.renewed
        try:
            body = self.ask(kind, told['number'], at)
        except Refused as error:
            if 'COPY ANOTHER' not in str(error):
                raise
            return None
        return body if self.renewed == before or self.stored(told) else None

    def list_part(self, folder, n, asked, told):
        """Fetch the list of the last part, and write it when it is whole."""
        every = []
        while len(every) < told['records']:
            body = self.of_part(told, PART_LIST, len(every) + 1)
            if body is None:
                raise Refused(f'copy: that machine has another copy by now, and the list of part {n} is not whole. The same command goes on')
            some = pages(body)
            if not some:
                raise Refused(f'copy: the list of part {n} ends behind {len(every)} records')
            every += some
        path = part_path(folder, n)
        with contextlib.suppress(FileNotFoundError):  # of a list that was not whole
            os.remove(part_path(folder, n, 'bin'))
        with open(path + '.new', 'w', encoding='ascii') as file:
            file.write(f'{asked}\n{" ".join(f"{name}={value:#x}" for name, value in told.items())}\n')
            file.writelines(f'{page_line(r)}\n' for r in every)
        os.replace(path + '.new', path)

    def fetch(self, folder, n, told, end):
        """Fetch the pages of a part that its file does not have yet.
        @return how many it has. Fewer than there are: the store has another copy now."""
        with open(part_path(folder, n, 'bin'), 'ab') as file:
            got = pages_there(folder, n, told)
            file.truncate(got * PAGE)
            if got >= told['kept'] or not self.stored(told):
                return got
            begin, first, said = time.monotonic(), got, None
            while got < told['kept']:
                if end is not None and time.monotonic() >= end:
                    raise Refused(f'copy: broken off, with {got} of {told["kept"]} pages of part {n}. The same command goes on')
                page = self.of_part(told, PART_PAGE, got + 1)
                if page is None:
                    return got
                file.write(page)
                file.flush()
                got += 1
                now, left = time.monotonic(), told['kept'] - got
                if said is None and left and now - begin >= SAMPLE:
                    said = now
                    self.out(f'part {n}: {left} pages to fetch, about {left * (now - begin) / (got - first) / 60:.1f} minutes' +
                             ('' if told['end'] == PART_END.index('done') else ', and more parts behind it'))
                elif said is not None and now - said > 60:
                    said = now
                    self.out(f'part {n}: {got} of {told["kept"]} pages')
        return got

    def copied(self, folder, count):
        """What is there, and what is missing."""
        total, lines, files, unknown, once = collections.Counter(), collections.Counter(), 0, [], []
        parts = [read_part(folder, n) for n in range(1, count + 1)]
        for n, (_, told, rows) in enumerate(parts, 1):
            behind = parts[n][1]['from'] if n < count else 2**64  # the next part has all from there on, if this one is not whole
            files += pages_there(folder, n, told)
            for what, address, size, _, changing in rows:
                if address < behind:
                    total[what] += size
                    lines[what] += 1
                    total['changing'] += changing
            if told['compared'] < told['kept'] + told['zero']:
                once.append((n, told['compared'], told['kept'] + told['zero']))
            if n > 1 and told['process'] and told['moved'] == UNKNOWN:
                unknown.append(n)
        self.out(f'copied parts={count} pages={files} zero={total["zero"]} folder={folder}')
        if count > 1:
            self.out(f'copied at {count} moments: pages of one part were in memory together, and of two parts nobody can say that')
        for n in unknown:
            self.out(same_process(n))
        if total['changing']:
            self.out(f'copied changing={total["changing"]}: pages that a device, or the firmware (SMM), has written while they were '
                     'copied. They can be half old, and one that the list has as zero was not zero any more at the end')
        for n, compared, there in once:
            self.out(f'part {n}: only {compared} of {there} pages were read twice, as the time of the hold was over. Of the others nobody '
                     'can say whether a device has written them meanwhile')
        if total['absent']:
            self.out(f'missing absent={total["absent"]}: pages that are not present in the page tables, in {lines["absent"]} lines of the list. '
                     'They can still be in memory. If the entry of one names a frame, `frames` fetches that, at a later moment')
        if total['refused']:
            self.out(f'missing refused={total["refused"]}: devices, memory of the hypervisor, or entries that no processor takes, in '
                     f'{lines["refused"]} lines of the list')

    def physical(self, address, size):
        self.show(PHYSICAL, self.number(address), int(size, 0), address=self.number(address))

    def memory(self, process, address, size):
        self.show(MEMORY, self.process(process), self.number(address), int(size, 0), address=self.number(address))

    def do(self, line):
        """Carry a command out. A wrong one is Refused."""
        name, *rest = (word.strip('"') for word in shlex.split(line, posix=False))
        plain = {'state': (STATE, 0), 'processors': (PROCESSORS, 0), 'processes': (PROCESSES, 0), 'registers': (REGISTERS, 1),
                 'disarm': (DISARM, 1), 'site': (SITE, 1), 'unwatch': (UNWATCH, 0), 'watching': (WATCHING, 0),
                 'untrack': (UNTRACK, 0), 'untrap': (UNTRAP, 1), 'uncalls': (UNCALLS, 0)}
        more = {'physical': (self.physical, 2, 2), 'memory': (self.memory, 3, 3), 'find': (self.find, 1, 2),
                'arm': (self.arm, 1, 4), 'watch': (self.watch, 1, 2), 'records': (self.records, 0, 1),
                'again': (self.again, 1, 1), 'trap': (self.trap, 1, 4), 'traps': (self.traps, 0, 0), 'calls': (self.calls, 0, 2),
                'track': (self.track, 0, 1), 'tracking': (self.tracking, 0, 0), 'caught': (self.caught, 0, 1), 'save': (self.save, 1, 99),
                'copy': (self.copy, 2, 4), 'frames': (self.frames, 3, 4),
                'sleep': (lambda seconds: self.s.sleep(float(seconds)), 1, 1), 'leave': (self.leave, 1, 2), 'quiet': (self.quiet, 0, 0)}
        try:
            if name in plain and len(rest) == plain[name][1]:
                self.show(plain[name][0], *(int(word, 0) for word in rest))
            elif name in more and more[name][1] <= len(rest) <= more[name][2]:
                more[name][0](*rest)
            else:
                raise Refused(f'no such command: {line}')
        except Refused as error:
            if 'ORDER ALONE' not in str(error):
                raise
            self.renew()
            raise Refused(f'{name}: the session had ended before it was done. Order it again, behind the sites and the watch '
                          'that it needs') from None
        except (ValueError, struct.error) as error:
            raise Refused(f'{line}: {error}') from None
        except OSError as error:
            if name not in ('save', 'copy', 'frames'):  # else it is --log or --raw, whose error ends the session
                raise
            raise Refused(f'{name}: {error}') from None


def typed(session):
    """Commands from the standard input. The session is kept while nobody types."""
    lines = queue.Queue()
    threading.Thread(target=read_lines, args=(lines,), daemon=True).start()
    while True:
        try:
            line = lines.get_nowait()
        except queue.Empty:
            session.sleep(0.05)
            continue
        if line is None:
            return
        if line.strip():
            yield line.strip()


def read_lines(lines):
    for line in iter(sys.stdin.readline, ''):
        lines.put(line)
    lines.put(None)


def replay(path, out=print):
    """What a file of --raw says, without a hypervisor. The orders are not in it, so memory is shown from
    address 0 on. Of a session with another version of the orders only the log is shown, and 1 is returned."""
    def text(data):
        line = data.decode('ascii').rstrip('\r\n')
        if line:
            out(line)

    ear = Ear(text)
    tsc = hz = None
    window, version, cpus, foreign = 1, VERSION, None, False
    with open(path, 'rb') as file:
        for line in file.read().splitlines(True):
            for kind, number, body in ear.hear(line):
                hello = kind in (HELLO | 0x80, RESUME | 0x80)
                if version != VERSION and not hello:
                    continue  # its answers can have another form, and the same length
                try:
                    body = body if kind == REFUSED else checked(kind & 0x7F, body, cpus)
                except Refused as error:
                    out(f'#{number} {error}')
                    ear.damaged += 1
                    continue
                if hello:
                    version, window, cpus, hz, tsc = words(body)[:5]
                for shown in show(kind, body, 0, tsc, hz, window, cpus):
                    out(f'#{number} {shown}')
                if version != VERSION:
                    out(f'the hypervisor had version {version} of the orders, this program has {VERSION}: '
                        'its answers are left out, only its log is shown')
                    foreign = True
    if ear.damaged:
        out(f'frames damaged={ear.damaged}')
    return 1 if ear.damaged or foreign else 0


def connect(name, wait):
    """The pipe of a virtual machine is there only while the machine runs."""
    end = time.monotonic() + wait
    while True:
        try:
            return open_link(name)
        except OSError as error:
            if time.monotonic() > end:
                raise Nobody(f'{name}: {error}') from None
            time.sleep(0.2)


def give_up(session):
    """End what is still there: else its sites stay up for 20 s more, or for ever."""
    if session and (session.on or session.kept):
        try:
            if session.kept:
                session.begin(SILENT)  # Hello takes them down
            session.bye(LAST)
        except (Nobody, Refused, KeyboardInterrupt):
            pass
        except OSError as error:  # hvlink.py: Bye goes out also if its counter cannot be stored
            print(f'hvorder: at the end: {error}', file=sys.stderr)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('link', nargs='?')
    parser.add_argument('commands', nargs='*', metavar='COMMAND')
    parser.add_argument('--state', metavar='FOLDER', help='folder for the key and the counter of link:FILE')
    parser.add_argument('--log', help='file for the log of the hypervisor')
    parser.add_argument('--raw', help='file for every byte that comes')
    parser.add_argument('--wait', type=float, default=300, help='seconds to knock (300)')
    parser.add_argument('--replay', metavar='FILE', help='read a file of --raw')
    args = parser.parse_intermixed_args(argv)
    if args.replay:
        return replay(args.replay)
    if not args.link:
        parser.error('LINK is missing')
    if args.link.startswith('link:') != bool(args.state):
        parser.error('link:FILE needs --state FOLDER, and no other LINK has one')
    if 'quiet' in (command.strip() for command in args.commands[:-1]):
        parser.error('quiet ends the session: nothing can come behind it')
    link = log = raw = session = None
    code = 0

    def text(data):
        log.write(data)
        log.flush()

    try:
        link = connect(args.link, args.wait)
        # Not before: whoever starts the machine may first delete the log of the last one.
        log = open(args.log, 'wb', buffering=0) if args.log else sys.stderr.buffer
        raw = open(args.raw, 'wb') if args.raw else None
        if args.state:  # behind the port, which only one program can have: two states in one folder would undo each other
            session = packets().Session(sys.modules[__name__], link, packets().State(args.state), text, raw)
        else:
            session = Session(link, text, raw)
        session.begin(args.wait)
        print(f'session version={session.version} window={session.window} processors={session.cpus} hz={session.hz}', flush=True)
        analyst = Analyst(session, lambda line: print(line, flush=True))
        for command in args.commands or typed(session):
            try:
                analyst.do(command)
            except Refused as error:
                print(f'refused {error}', flush=True)
                code = 1
                if args.commands:  # the next ones count on this one
                    break
            if not session.on:  # quiet
                break
        if session.on:
            session.bye(LAST)
    except (Nobody, Refused) as error:
        print(f'hvorder: {error}', file=sys.stderr)
        code = 2 if isinstance(error, Nobody) else 1
    except OSError as error:  # of --log, --raw or the state of hvlink.py: the disk is full, for example
        print(f'hvorder: {error}', file=sys.stderr)
        code = 2
        if session:
            session.raw, session.ear.text = None, lambda data: None
            give_up(session)
    except KeyboardInterrupt:
        code = 1
        give_up(session)
    finally:
        if link:
            link.close()
        for file in (raw, log if args.log else None):
            if file:
                with contextlib.suppress(OSError):  # each write was flushed, so this one was told above
                    file.close()
        if session and session.gaps is not None:
            print(f'log gaps={session.gaps} missing={session.missing}', flush=True)
    return code


if __name__ == '__main__':
    sys.exit(main())
