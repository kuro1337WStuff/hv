/* Host test of the looks of firmware/ip_serial.h: a PC on a line without any delay sends one order behind the other,
 * those that close the gate of the nested map, and the machine still runs for half of the time. Meanwhile nothing
 * that the PC sends is lost, and answers and the end of a session do not wait for that pause. While nothing moves few
 * exits look at the port, and an exchange has a look at each one.
 *
 * The line, the orders and the session are the real ones of ip_order.h. The port is that of the images whose guest is
 * the PC (IpCallPort), with 16 bytes each way. The rest of the machine is ip_serial_board.h.
 * cl /nologo /std:c11 /O2 /W4 /WX /TC lab\tests\ip_serial_test.c */
#define HV_NPT_HOST_TYPES 1
#define HV_IP_ORDERS 2
#include "ip_serial_board.h"

/* ---- the PC ---- */
static struct {
    uint8_t line[64];                 /* the order */
    unsigned bytes, sent, taken;      /* `taken`: as acknowledged */
    unsigned number, kind, answers, lost;
    uint8_t frame[2];                 /* of the answer: its kind and its number */
    unsigned bits;
    int in;
    unsigned window;                  /* bytes ahead of the acknowledgement */
    int deaf;                         /* it takes nothing from the port, and sends nothing */
} pc;
static void send(unsigned kind, uint64_t a, uint64_t b, uint64_t c)
{
    const uint64_t word[3] = {a, b, c};
    const unsigned words = (unsigned)ip_serial_words(kind), all = 8 + 8 * words;
    uint8_t frame[64] = {(uint8_t)kind, (uint8_t)++pc.number, (uint8_t)(8 * words)};
    memcpy(frame + 4, word, 8 * words);
    const uint32_t sum = ip_serial_sum(frame, all - 4);
    memcpy(frame + all - 4, &sum, 4);
    pc.kind = kind;
    pc.sent = pc.taken = pc.bytes = 0;
    pc.line[pc.bytes++] = 0xc0;
    for (unsigned bit = 0; bit < 8 * all; bit += 6) {
        unsigned six = 0;
        for (unsigned i = 0; i < 6 && bit + i < 8 * all; ++i) six |= (frame[(bit + i) / 8] >> (bit + i) % 8 & 1u) << i;
        pc.line[pc.bytes++] = (uint8_t)(0x80 | six);
    }
    pc.line[pc.bytes++] = 0xc1;
}
/** What it does between two exits: read all, and send as far ahead of the acknowledgement as the window lets it. */
static void talk(void)
{
    if (pc.deaf) return;
    for (; board.port.out_next < board.port.out_count; ++board.port.out_next) {
        const uint8_t byte = board.port.out[board.port.out_next];
        if (byte >> 4 == 0xe) pc.taken += (byte - pc.taken) & 15;
        else if (byte == 0xc0) { pc.in = 1; pc.bits = 0; memset(pc.frame, 0, sizeof pc.frame); }
        else if (byte == 0xc1) pc.answers += pc.in && pc.frame[0] == (pc.kind | 0x80) && pc.frame[1] == (uint8_t)pc.number;
        else for (unsigned i = 0; i < 6; ++i, ++pc.bits) if (pc.bits < 16) pc.frame[pc.bits / 8] |= (byte >> i & 1) << pc.bits % 8;
    }
    board.port.out_next = board.port.out_count = 0;
    for (; pc.sent < pc.bytes && pc.sent - pc.taken < pc.window; ++pc.sent)
        if (board.port.in_count < sizeof board.port.in) board.port.in[board.port.in_count++] = pc.line[pc.sent];
        else ++pc.lost;
}
/** The guest runs, and the processor exits. */
static void step(void)
{
    ticks += Step;
    talk();
    leaves();
}
static void steps(unsigned n) { while (n--) step(); }
/** @return how many of so many exits have looked. */
static uint64_t looks_in(unsigned n)
{
    const uint64_t before = board.heard.looks;
    steps(n);
    return board.heard.looks - before;
}
static int answered(void)
{
    const unsigned before = pc.answers;
    for (unsigned n = 0; n < 100000 && pc.answers == before; ++n) step();
    return pc.answers == before + 1;
}
static void fresh(uint64_t closing)
{
    board_new(closing);
    memset(&pc, 0, sizeof pc);
    pc.window = IpSerialWindow;
}
/** A session in which nothing has moved for a while. */
static int silent(uint64_t closing)
{
    fresh(closing);
    send(IpSerialHello, 0, 0, 0);
    CHECK(answered());
    steps(Silent / Step);
    return 0;
}

/** Orders without a break, each kind alone and then all in turn. */
static int check_half(void)
{
    for (unsigned kind = 0; kind <= Closes; ++kind) {
        fresh(20000);
        send(IpSerialHello, 0, 0, 0);
        CHECK(answered() && board.line.session.on);
        const uint64_t begin = ticks, before = stood;
        for (unsigned n = 0; n < 60; ++n) {
            const unsigned k = kind < Closes ? kind : n % Closes;
            send(closes[k].kind, closes[k].word[0], closes[k].word[1], closes[k].word[2]);
            CHECK(answered());
        }
        CHECK(stood - before >= 60 * slow && 2 * (stood - before) <= ticks - begin + 2 * slow);
        CHECK(4 * (stood - before) > ticks - begin); /* and the pause is no longer than that */
        CHECK(!pc.lost && !board.line.session.damaged);
    }
    return 0;
}
/** The pause takes nothing from anybody but the time of the next order. */
static int check_rests(void)
{
    fresh(20000);
    send(IpSerialHello, 0, 0, 0);
    CHECK(answered());
    /* The answer goes out in the pause, and what comes in it is taken behind it, as a whole. */
    CHECK(ip_serial_rests(&board.line, ticks));
    const uint64_t rests = board.line.rests, bytes = board.heard.bytes;
    send(IpSerialProcessors, 0, 0, 0);
    while (ip_serial_rests(&board.line, ticks + Step)) {
        step();
        CHECK(board.heard.bytes == bytes);
    }
    CHECK(ticks < rests && answered() && ticks >= rests && ticks - rests < 100 * Step);
    /* An order that closes nothing has next to none. */
    CHECK(!ip_serial_rests(&board.line, ticks) && stood == slow);
    /* So has the end of a session, and the line waits for the next knock behind it. A look that is left out for the
     * pause is none that another processor's line has cost, and none at the port. */
    send(IpSerialRegisters, 1, 0, 0);
    CHECK(answered());
    send(IpSerialBye, 0, 0, 0);
    CHECK(answered()); /* it ends in the look that sends the last byte */
    CHECK(lines == 2 && !board.line.session.open && stood == 3 * slow && ip_serial_rests(&board.line, ticks));
    CHECK(board.line.rests - ticks <= slow + Step);
    const uint64_t looks = board.heard.looks;
    ticks += IP_SERIAL_LOOK;
    step();
    CHECK(!board.heard.busy && board.heard.looks == looks);
    ticks += 2 * slow;
    step();
    CHECK(board.heard.looks == looks + 1);
    send(IpSerialHello, 0, 0, 0);
    for (unsigned n = 0; n < 200 && !board.line.session.on; ++n) { ticks += IP_SERIAL_LOOK; step(); }
    CHECK(board.line.session.on && board.knocks == 2 && !pc.lost && !board.line.session.damaged);
    /* A session that ends by itself takes its sites down as well, in a look without any order. */
    while (ip_serial_waits(&board.line)) step();
    const uint64_t before = stood;
    ticks += IP_SERIAL_QUIET;
    step();
    CHECK(!board.line.session.open && stood == before + slow && ip_serial_rests(&board.line, ticks));
    return 0;
}

/** An exchange has a look at each exit: it takes as many as the window, the port and the lines make. */
static int check_exchange(void)
{
    static const struct { uint8_t kind; uint64_t word[3]; } asks[] = {{IpSerialState, {0}}, {IpSerialMemory, {0x1000, 0x2000, 0x1000}}};
    if (silent(0)) return 1;
    for (unsigned n = 0; n < 6; ++n) {
        send(asks[n % 2].kind, asks[n % 2].word[0], asks[n % 2].word[1], asks[n % 2].word[2]);
        uint64_t before = board.heard.bytes;
        while (board.heard.bytes == before) step(); /* the first bytes wait for a look: check_silent() */
        before = one.exits;
        CHECK(answered());
        const unsigned windows = (pc.bytes + IpSerialWindow - 1) / IpSerialWindow, places = sizeof board.port.out;
        /* The last window and the first bytes of the answer share a look, and in the last exit the PC only reads. With
         * several windows each has its acknowledgement, and the last one goes with the answer. */
        CHECK(one.exits - before == windows - 1 + (1 + board.line.answer.line + places - 1) / places);
        /* The PC thinks for a while, and its next order still finds a look at the next exit. */
        CHECK(looks_in(Reply / Step) == Reply / Step);
        send(IpSerialProcessors, 0, 0, 0);
        before = board.heard.bytes;
        step();
        CHECK(board.heard.bytes == before + pc.bytes && answered());
        steps(Silent / Step);
    }
    /* The PC reads nothing for a while: as soon as it does, the next exit fills the port again. */
    send(IpSerialMemory, 0x1000, 0x2000, 0x1000);
    while (!ip_serial_waits(&board.line) || !board.port.out_count) step();
    pc.deaf = 1;
    CHECK(looks_in(Silent / Step) == Silent / Step && board.port.out_count == sizeof board.port.out);
    pc.deaf = 0;
    step();
    CHECK(board.port.out_count == sizeof board.port.out && answered());
    /* Before Hello has told the window the PC sends byte by byte. The knock is the first, and each other one is taken at
     * the exit behind it. */
    fresh(0);
    pc.window = 1;
    send(IpSerialHello, 0, 0, 0);
    while (!board.line.session.open) step();
    const uint64_t knocked = one.exits;
    while (!board.line.session.on) step();
    CHECK(one.exits - knocked == pc.bytes - 1);
    return 0;
}

/** In a session in which nothing moves one exit in 1 ms looks, and an order is taken at the first that may. */
static int check_silent(void)
{
    enum { Many = 100 };
    if (silent(0)) return 1;
    const uint64_t looks = looks_in(Many * Look / Step);
    CHECK(looks >= Many - 1 && looks <= Many + 1);
    for (unsigned late = 0; late <= Look / Step; ++late) {
        steps(Silent / Step + late);
        send(IpSerialState, 0, 0, 0);
        const uint64_t bytes = board.heard.bytes;
        for (int due = 0; !due;) {
            due = ticks + Step - looked >= Look;
            step();
            CHECK((board.heard.bytes != bytes) == due);
        }
        CHECK(answered());
    }
    /* An exit that does not look still meets the process that it has interrupted at CPL 3. */
    steps(Silent / Step);
    while (looked != ticks) step();
    one.vmcb[0x4cb] = 3;    /* CPL (AMD APM vol. 2, 24593 Rev. 3.46, physical pp. 1247 and 1248) */
    one.vmcb[0x551] = 0x50; /* CR3 = 0x5000 (p. 1249) */
    CHECK(!looks_in(1) && board.met.seen[0].process == 0x5000 && board.met.seen[0].times == 1);
    one.vmcb[0x4cb] = 0;
    /* The end comes at the first look behind it. */
    ticks += IP_SERIAL_QUIET - 2 * Silent;
    const uint64_t end = board.line.session.end;
    while (board.line.session.open) step();
    CHECK(ticks - end < Look + Step);
    /* Without a session it stays at one in 1 ms, right behind the last byte too. */
    fresh(0);
    CHECK(looks_in(Many * Look / Step) <= Many + 1);
    send(IpSerialHello, 0, 0, 0);
    CHECK(answered());
    send(IpSerialBye, 0, 0, 0);
    while (board.line.session.open) step();
    CHECK(looks_in(10 * Look / Step) <= 11);
    /* Nor is any process met then. */
    one.vmcb[0x4cb] = 3;
    one.vmcb[0x551] = 0x50;
    steps(2 * Look / Step);
    CHECK(!board.met.seen[0].times);
    /* Any byte makes the line of a session near, also one that belongs to no order and gets no answer. */
    if (silent(0)) return 1;
    const uint64_t before = board.heard.bytes;
    board.port.in[board.port.in_count++] = 'x';
    while (board.heard.bytes == before) step();
    CHECK(looks_in(Reply / Step) == Reply / Step);
    return 0;
}

/** Where the two times of the rule begin, when a look has work that lasts. */
static int check_begins(void)
{
    /* The 1 ms begins with the look: the end of a session takes a quarter of it here. */
    fresh(Look / 4);
    send(IpSerialHello, 0, 0, 0);
    CHECK(answered());
    send(IpSerialBye, 0, 0, 0);
    while (board.line.session.open) step();
    const uint64_t last = looked;
    while (looked == last) step();
    CHECK(looked - last >= Look && looked - last < Look + Step);
    /* The 20 ms begin behind the work. This order lasts 15 ms and gives up for an INIT, so its acknowledgement is all
     * that goes out, and no later look begins them anew. The machine runs for 15 ms, and the exits behind that look. */
    if (silent(Reply)) return 1;
    map_fails = 1;
    send(IpSerialRegisters, 1, 0, 0);
    while (stood == slow) step();
    while (ip_serial_rests(&board.line, ticks + Step)) step();
    CHECK(looks_in(4 * Look / Step) == 4 * Look / Step);
    return 0;
}

/** In a session a look that could not read the port puts the next one off by nothing. */
static int check_kept_out(void)
{
    /* Another processor writes its line. */
    for (unsigned n = 1; n <= Look / Step; ++n) {
        if (silent(0)) return 1;
        while (looked != ticks) step();
        send(IpSerialState, 0, 0, 0);
        const uint64_t bytes = board.heard.bytes;
        board.log_lock = 2;
        steps(Look / Step + n);
        CHECK(board.heard.busy && board.heard.bytes == bytes);
        board.log_lock = 0;
        step();
        CHECK(board.heard.bytes == bytes + pc.bytes);
    }
    /* The machine runs behind an order that has lasted longer than the line is near. */
    for (unsigned n = 0; n < 10; ++n) {
        if (silent(Silent + n * Step * 5)) return 1;
        send(IpSerialRegisters, 1, 0, 0);
        CHECK(answered());
        send(IpSerialState, 0, 0, 0);
        const uint64_t bytes = board.heard.bytes;
        while (ip_serial_rests(&board.line, ticks + Step)) step();
        CHECK(board.heard.bytes == bytes);
        step();
        CHECK(board.heard.bytes == bytes + pc.bytes);
    }
    /* Without one nobody waits for it, and it stays at one look in 1 ms. */
    fresh(0);
    board.log_lock = 2;
    CHECK(looks_in(100 * Look / Step) <= 101 && board.heard.busy);
    return 0;
}

/** Between the knock and Hello the looks are those of a session, and no process is met yet. */
static int check_knocked(void)
{
    for (unsigned n = 1; n <= Look / Step; ++n) {
        fresh(0);
        board.port.in[board.port.in_count++] = IpSerialBegin;
        while (!board.line.session.open) step();
        one.vmcb[0x4cb] = 3;    /* as in check_silent() */
        one.vmcb[0x551] = 0x50;
        steps(Silent / Step);
        while (looked != ticks) step();
        CHECK(board.line.session.open && !board.line.session.on && !board.met.seen[0].times);
        /* Another processor writes its line, and the next byte of the PC is taken at the first exit behind that. */
        const uint64_t bytes = board.heard.bytes;
        board.port.in[board.port.in_count++] = 'x';
        board.log_lock = 2;
        steps(Look / Step + n);
        CHECK(board.heard.busy && board.heard.bytes == bytes);
        board.log_lock = 0;
        step();
        CHECK(board.heard.bytes == bytes + 1);
    }
    return 0;
}

/** Each order of a trap asks for what it says. */
static int check_traps(void)
{
    fresh(20000);
    send(IpSerialHello, 0, 0, 0);
    CHECK(answered());
    send(IpSerialTrap, 0x2000, 3, 16);
    CHECK(answered() && trapped.what == IpTrapArm && trapped.first == 0x2000 && trapped.cpl == 3 && trapped.most == 16);
    send(IpSerialTrapAgain, 0x41, 0, 0);
    CHECK(answered() && trapped.what == IpTrapAgain && trapped.first == 0x41);
    send(IpSerialUntrap, 0x42, 0, 0);
    CHECK(answered() && trapped.what == IpTrapDisarm && trapped.first == 0x42);
    /* A level that is none stays one, also if its low half is. */
    send(IpSerialTrap, 0x2000, UINT64_C(0x100000003), 16);
    CHECK(answered() && trapped.what == IpTrapArm && trapped.cpl > 3);
    return 0;
}

/** Each order of the call view asks for what it says, and a list that is longer than one answer comes whole: each place
 * once, in its order, with what was counted in front of it. */
static int check_calls(void)
{
    enum { Places = 150, Fit = 83, Seen = 11, Head = 14, Each = 48 }; /* 14 quadwords, and 83 places with a word more: 4096 bytes */
    uint64_t word[Head], from = 0;
    unsigned got = 0, answers = 0;
    fresh(20000);
    memset(&counts, 0, sizeof counts);
    for (unsigned i = 0; i < Seen; ++i) ((uint64_t *)&counts.seen)[i] = 1000 + i;
    track.traps.share = 1000 + Seen;
    track.traps.least[0] = 1001 + Seen;
    track.traps.least[1] = track.traps.way = 1;
    counts.seen.ranges = 200;
    counts.range[199].from = 0x401000 + 60; /* the return addresses of the places 60 to 89 lie in it */
    counts.range[199].to = 0x401000 + 90;
    for (unsigned i = 0; i < Places; ++i) {
        IpCallPlace *p = &counts.place[i + 1 < Places ? 7 + 50 * i : IpCallPlaces - 1]; /* with gaps, up to the last one */
        p->function = 0x7000 + i;
        p->back = 0x401000 + i;
        p->count = 1 + i;
        p->first = 5000 + i;
        p->last = 6000 + i;
    }
    send(IpSerialHello, 0, 0, 0);
    CHECK(answered());
    send(IpSerialCalls, 0x7000, 0x9000, 0);
    CHECK(answered() && called.what == IpCallsName && called.from == 0x7000 && called.to == 0x9000);
    memcpy(word, board.line.answer.byte + 4, 16);
    CHECK(board.line.answer.bytes == 4 + 16 + 4 && word[0] == 1000 && word[1] == 200);
    send(IpSerialCallsAgain, 0, 0, 0);
    CHECK(answered() && called.what == IpCallsAgain && board.line.answer.bytes == 4 + 16 + 4);
    send(IpSerialUncalls, 0, 0, 0);
    CHECK(answered() && called.what == IpCallsEnd && board.line.answer.bytes == 4 + 16 + 4);
    do {
        const unsigned here = Places - got < Fit ? Places - got : Fit;
        send(IpSerialCalled, from, 0, 0);
        CHECK(answered() && board.line.answer.bytes == 4 + 8 * Head + Each * here + 4);
        memcpy(word, board.line.answer.byte + 4, sizeof word);
        for (unsigned i = 1; i < Head; ++i) CHECK(word[i] == (i == 3 ? 200 : 999 + i));
        for (unsigned i = 0; i < here; ++i, ++got) {
            uint64_t place[6];
            memcpy(place, board.line.answer.byte + 4 + 8 * Head + Each * i, sizeof place);
            CHECK(place[0] == 0x7000 + got && place[1] == 0x401000 + got && place[2] == 1 + got && place[3] == 5000 + got &&
                  place[4] == 6000 + got && place[5] == (got >= 60 && got < 90));
        }
        CHECK(!word[0] == (got == Places) && (!word[0] || word[0] > from));
        from = word[0];
        ++answers;
    } while (from);
    CHECK(got == Places && answers == 2);
    return 0;
}

/** The last words of the registers: KernelGsBase, LSTAR and CSTAR (AMD APM vol. 2, 24593 Rev. 3.46, physical p. 1249). */
static int check_registers(void)
{
    static const uint16_t at[] = {0x620, 0x608, 0x610};
    enum { Words = 51, Last = sizeof at / sizeof at[0] };
    uint64_t value;
    fresh(20000);
    for (unsigned i = 0; i < Last; ++i) {
        value = UINT64_C(0xfffff80000001000) + i;
        memcpy(other.vmcb + at[i], &value, 8);
    }
    send(IpSerialHello, 0, 0, 0);
    CHECK(answered());
    send(IpSerialRegisters, 1, 0, 0);
    CHECK(answered() && board.line.answer.bytes == 4 + 8 * Words + 4);
    for (unsigned i = 0; i < Last; ++i) {
        memcpy(&value, board.line.answer.byte + 4 + 8 * (Words - Last + i), 8);
        CHECK(value == UINT64_C(0xfffff80000001000) + i);
    }
    return 0;
}

/** The longest stretches go out while there is room for those of all. Else none is told, and none is taken: one that
 * the PC never hears of must not be begun anew. */
static int check_rows(void)
{
    fresh(0);
    send(IpSerialHello, 0, 0, 0);
    CHECK(answered());
    for (board.cpus = 73; board.cpus <= 74; ++board.cpus) {
        const int whole = board.cpus == 73;
        ip_outside_note(&other.outside.out, 5000, 0x61);
        ip_outside_note(&other.outside.held, 300, 0x61);
        send(IpSerialProcessors, 0, 0, 0);
        CHECK(answered() && board.line.answer.bytes == IpSerialFrame + 8 * (whole ? 7 : 3) * board.cpus);
        CHECK(!other.outside.out == whole && !other.outside.held == whole);
    }
    return 0;
}

int main(void)
{
    if (check_half() || check_rests() || check_exchange() || check_silent() || check_begins() || check_kept_out() ||
        check_knocked() || check_traps() || check_calls() || check_registers() || check_rows())
        return 1;
    puts("ip_serial: whatever the PC orders, the machine runs for half of the time, and a silent line has few looks");
    return 0;
}
