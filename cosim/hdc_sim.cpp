// RTL simulation back end for the board library (-DHDC_SIM).
// The unchanged applications and hdc_processor.c run on the PC; register
// accesses and DMA transfers are carried out on the Verilator model of top.v.
//
// Environment: STALL=p   withhold input words in p percent of the cycles of
//                        run-mode transfers (as a DMA that pauses would do)
//              STALLCOM=1  the same for item memory transfers
//              OSTALL=p  the receiver is not ready in p percent of the cycles
//              SIM_CYCLES=file   append "run_cycles total_cycles" at exit
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <vector>
#include "Vtop.h"
#ifndef HDC_DIM
#define HDC_DIM 1024 // bits of a vector, as in hdc_processor.h
#endif
#define HDC_WORDS (HDC_DIM / 32)
#include "verilated.h"

static Vtop *d;
static unsigned long long cyc, run_cyc;
static int stall_pct, ostall_pct, stall_com;
static std::vector<uint32_t> outw;
static std::vector<size_t> tlast_at;

double sc_time_stamp() { return (double)cyc; }

static void tick()
{
    d->M_AXIS_TREADY = ostall_pct == 0 || rand() % 100 >= ostall_pct;
    d->S_AXI_ACLK = 0; d->AXIS_ACLK = 0; d->eval();
    if (d->M_AXIS_TVALID && d->M_AXIS_TREADY) {
        if (d->M_AXIS_TLAST) tlast_at.push_back(outw.size());
        outw.push_back(d->M_AXIS_TDATA);
    }
    d->S_AXI_ACLK = 1; d->AXIS_ACLK = 1; d->eval(); cyc++;
}

static void at_exit()
{
    const char *p = getenv("SIM_CYCLES");
    if (p) { FILE *f = fopen(p, "a"); if (f) { fprintf(f, "%llu %llu\n", run_cyc, cyc); fclose(f); } }
}

extern "C" void sim_init(void)
{
    d = new Vtop;
    stall_pct = getenv("STALL") ? atoi(getenv("STALL")) : 0;
    ostall_pct = getenv("OSTALL") ? atoi(getenv("OSTALL")) : 0;
    stall_com = getenv("STALLCOM") ? atoi(getenv("STALLCOM")) : 0;
    srand(1);
    d->S_AXI_ARESETN = 0; d->AXIS_ARESETN = 0; d->M_AXIS_TREADY = 1; d->S_AXIS_TVALID = 0; d->S_AXIS_TLAST = 0;
    d->S_AXI_AWVALID = 0; d->S_AXI_WVALID = 0; d->S_AXI_ARVALID = 0; d->S_AXI_BREADY = 1; d->S_AXI_RREADY = 1;
    for (int i = 0; i < 5; i++) tick();
    d->S_AXI_ARESETN = 1; d->AXIS_ARESETN = 1; tick();
    outw.clear();
    atexit(at_exit);
}

extern "C" void sim_top_write(unsigned addr, unsigned val)
{
    d->S_AXI_AWADDR = addr; d->S_AXI_WDATA = val; d->S_AXI_AWVALID = 1; d->S_AXI_WVALID = 1; d->S_AXI_BREADY = 1; tick();
    d->S_AXI_AWVALID = 0; d->S_AXI_WVALID = 0; tick(); tick();
}

extern "C" unsigned sim_top_read(unsigned addr)
{
    d->S_AXI_ARADDR = addr; d->S_AXI_ARVALID = 1; d->S_AXI_RREADY = 1; tick();
    d->S_AXI_ARVALID = 0; tick(); tick();
    unsigned v = d->S_AXI_RDATA; tick();
    return v;
}

extern "C" void sim_stream(const void *buf, unsigned nbytes, int run_mode, int want_result, int *out)
{
    if (nbytes % 4) { fprintf(stderr, "sim_stream: length %u is not a multiple of 4\n", nbytes); exit(2); }
    const uint8_t *b = (const uint8_t *)buf;
    const unsigned long n = nbytes / 4;
    unsigned long pos = 0;
    const unsigned long long c0 = cyc;
    if (want_result) { outw.clear(); tlast_at.clear(); }
    while (pos < n) {
        bool v = !((run_mode || stall_com) && stall_pct) || rand() % 100 >= stall_pct;
        uint32_t w = b[4 * pos] | b[4 * pos + 1] << 8 | b[4 * pos + 2] << 16 | (uint32_t)b[4 * pos + 3] << 24;
        d->S_AXIS_TVALID = v; d->S_AXIS_TDATA = v ? w : 0xdeadbeef; d->S_AXIS_TLAST = v && pos == n - 1; d->eval();
        bool acc = v && d->S_AXIS_TREADY;
        tick();
        if (acc) pos++;
    }
    d->S_AXIS_TVALID = 0; d->S_AXIS_TLAST = 0;
    for (int i = 0; i < 2; i++) tick();
    if (want_result) {
        long g = 0;
        while (outw.size() < HDC_WORDS) { tick(); if (++g > 200000) { fprintf(stderr, "sim_stream: no result from the HPU\n"); exit(3); } }
        for (int i = 0; i < HDC_WORDS; i++) out[i] = (int)outw[i];
        if (outw.size() != HDC_WORDS) { fprintf(stderr, "sim_stream: %zu result words\n", outw.size()); exit(3); }
        outw.clear();
    }
    if (run_mode) run_cyc += cyc - c0;
}

// RTL v0.5: send nbytes (may be 0) in run mode and receive nresults results of HDC_WORDS words
// (may be 0). The run must deliver exactly that many words, with TLAST on the last one only.
extern "C" void sim_stream_n(const void *buf, unsigned nbytes, unsigned nresults, int *out)
{
    if (nbytes % 4) { fprintf(stderr, "sim_stream_n: length %u is not a multiple of 4\n", nbytes); exit(2); }
    const uint8_t *b = (const uint8_t *)buf;
    const unsigned long n = nbytes / 4;
    unsigned long pos = 0;
    const unsigned long long c0 = cyc;
    outw.clear(); tlast_at.clear();
    while (pos < n) {
        bool v = !stall_pct || rand() % 100 >= stall_pct;
        uint32_t w = b[4 * pos] | b[4 * pos + 1] << 8 | b[4 * pos + 2] << 16 | (uint32_t)b[4 * pos + 3] << 24;
        d->S_AXIS_TVALID = v; d->S_AXIS_TDATA = v ? w : 0xdeadbeef; d->S_AXIS_TLAST = v && pos == n - 1; d->eval();
        bool acc = v && d->S_AXIS_TREADY;
        tick();
        if (acc) pos++;
    }
    d->S_AXIS_TVALID = 0; d->S_AXIS_TLAST = 0;
    const size_t want = (size_t)nresults * HDC_WORDS;
    long g = 0;
    while (outw.size() < want) { tick(); if (++g > 2000000) { fprintf(stderr, "sim_stream_n: %zu of %zu result words\n", outw.size(), want); exit(3); } }
    for (int i = 0; i < 300; i++) tick(); // words beyond the expected ones would show up here
    if (outw.size() != want) { fprintf(stderr, "sim_stream_n: %zu result words, expected %zu\n", outw.size(), want); exit(3); }
    if (nresults && !(tlast_at.size() == 1 && tlast_at[0] == want - 1)) { fprintf(stderr, "sim_stream_n: TLAST is not on the last word only (%zu marks)\n", tlast_at.size()); exit(3); }
    for (size_t i = 0; i < want; i++) out[i] = (int)outw[i];
    outw.clear(); tlast_at.clear();
    run_cyc += cyc - c0;
}
