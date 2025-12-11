#ifndef RRIP_REPL_H_
#define RRIP_REPL_H_

#include <cstdint>
#include <cassert>
#include "repl_policies.h"

// ============================================================================
// Static Re-Reference Interval Prediction with Hit Priority (SRRIP-HP)
// - Hit:        RRPV := 0
// - New fill:   RRPV := MAX_VALUE - 1
// - Victim:     pick any line with RRPV == MAX_VALUE; otherwise age all candidates
//
// Notes:
// * Typical config is 2-bit SRRIP with MAX_VALUE == 3.
// * This class assumes the framework calls replaced(id) after rank() returns 'id'.
// * Uses gm_calloc/gm_free for memory to match the rest of the codebase.
//
//  Important for this framework:
//  - On a miss, the sequence is: rank() -> replaced(id) -> update(id,...)
//  - We must NOT treat that first update() after replaced() as a hit.
//    Hence the just_inserted[] flag.
// ============================================================================

class SRRIPReplPolicy : public ReplPolicy {
protected:
    uint8_t*  rrpv_array;     // per-line RRPV
    uint8_t*  just_inserted;  // 1 if line was just inserted (miss fill), else 0
    uint32_t  numLines;       // number of cache lines managed
    uint32_t  MAX_VALUE;      // maximum RRPV value (e.g., 3 for 2-bit SRRIP)

public:
    // Disallow copy/move (raw-pointer ownership)
    SRRIPReplPolicy(const SRRIPReplPolicy&)            = delete;
    SRRIPReplPolicy& operator=(const SRRIPReplPolicy&) = delete;
    SRRIPReplPolicy(SRRIPReplPolicy&&)                 = delete;
    SRRIPReplPolicy& operator=(SRRIPReplPolicy&&)      = delete;

    explicit SRRIPReplPolicy(uint32_t _numLines, uint32_t _MAX_VALUE)
        : rrpv_array(nullptr),
          just_inserted(nullptr),
          numLines(_numLines),
          MAX_VALUE(_MAX_VALUE) {

        assert(numLines > 0);
        assert(MAX_VALUE >= 2 && "RRIP requires MAX_VALUE >= 2 for proper operation");

        rrpv_array     = gm_calloc<uint8_t>(numLines);
        just_inserted  = gm_calloc<uint8_t>(numLines);

        // Cold-start all lines at MAX so they are prime victims until filled
        for (uint32_t i = 0; i < numLines; ++i) {
            rrpv_array[i]    = static_cast<uint8_t>(MAX_VALUE);
            just_inserted[i] = 0;
        }
    }

    ~SRRIPReplPolicy() override {
        gm_free(rrpv_array);
        gm_free(just_inserted);
    }

    // On access (framework calls this on BOTH hits and after a miss fill):
    //  - If line was just inserted (after a miss), skip treating as hit.
    //  - Otherwise, it's a true hit: SRRIP-HP -> RRPV := 0.
    void update(uint32_t id, const MemReq* /*req*/) override {
        assert(id < numLines);

        if (just_inserted[id]) {
            // First access right after fill; keep insertion RRPV.
            just_inserted[id] = 0;
            return;
        }

        // True hit: SRRIP-HP sets RRPV to 0 (near-immediate re-reference)
        rrpv_array[id] = 0;
    }

    // After a victim slot is selected and a new line is filled there:
    // initialize to MAX-1 ("long" re-reference, but not the longest).
    void replaced(uint32_t id) override {
        assert(id < numLines);
        rrpv_array[id]    = (MAX_VALUE > 0)
                            ? static_cast<uint8_t>(MAX_VALUE - 1)
                            : 0;
        just_inserted[id] = 1;  // mark as just inserted so next update() is skipped
    }

    // Victim selection:
    // Repeatedly search candidates for RRPV == MAX; if none, age all
    // candidates (saturate at MAX) and retry.
    template <typename C>
    inline uint32_t rank(const MemReq* /*req*/, C cands) {
        for (;;) {
            bool saw_any = false;

            // 1) Look for an immediate victim (RRPV == MAX)
            for (auto ci = cands.begin(); ci != cands.end(); ci.inc()) {
                saw_any = true;
                uint32_t id = *ci;
                assert(id < numLines);
                if (rrpv_array[id] == MAX_VALUE) {
                    return id;  // victim chosen; caller will invoke replaced(id)
                }
            }
            assert(saw_any && "SRRIP rank(): candidate set is empty");

            // 2) Age all candidates (saturate at MAX)
            for (auto ci = cands.begin(); ci != cands.end(); ci.inc()) {
                uint32_t id = *ci;
                assert(id < numLines);
                if (rrpv_array[id] < MAX_VALUE) {
                    ++rrpv_array[id];
                }
            }
            // Loop until some candidate reaches MAX.
        }
    }

    DECL_RANK_BINDINGS;
};


// ============================================================================
//  DRRIP (Dynamic Re-Reference Interval Prediction)
//  Using SRRIP + BRRIP + Set Dueling w/ PSEL counter
//
//  Set Dueling Logic:
//  - High PSEL (≥512): SRRIP is performing better → followers use SRRIP
//  - Low PSEL (<512):  BRRIP is performing better → followers use BRRIP
//  - SRRIP monitor miss → SRRIP performing poorly → decrement PSEL (favor BRRIP)
//  - BRRIP monitor miss → BRRIP performing poorly → increment PSEL (favor SRRIP)
//
//  Same hit vs. fill issue exists here, so we use just_inserted[] as well.
// ============================================================================

class DRRIPReplPolicy : public ReplPolicy {
protected:
    uint8_t*  rrpv_array;
    uint8_t*  just_inserted;   // 1 if line was just inserted (miss fill), else 0
    uint32_t  numLines;
    uint32_t  MAX_VALUE;
    uint32_t  ways;
    uint32_t  numSets;

    uint32_t  psel;         // policy selector counter (10-bit: 0..1023)
    uint32_t  pselMax;      // max psel value (1023 for 10-bit)
    uint32_t  brripCtr;     // BRRIP probabilistic counter for epsilon

    // Helper: get set index from line id
    inline uint32_t getSetIdx(uint32_t id) const { return id / ways; }

    // Set Dueling Monitors (SDMs)
    // We use first 32 sets for SRRIP monitors, next 32 for BRRIP monitors
    inline bool isSRRIPMon(uint32_t s) const { return s < 32; }
    inline bool isBRRIPMon(uint32_t s) const { return s >= 32 && s < 64; }
    inline bool isFollower(uint32_t s) const {
        return !isSRRIPMon(s) && !isBRRIPMon(s);
    }

    // PSEL counter manipulation (saturating counter)
    inline void pselInc() { if (psel < pselMax) ++psel; }
    inline void pselDec() { if (psel > 0)       --psel; }

    // Policy selection for follower sets
    // Higher PSEL means SRRIP is performing better, so use SRRIP
    // Lower PSEL means BRRIP is performing better, so use BRRIP
    inline bool useSRRIPForFollowers() const {
        return psel >= (pselMax >> 1);  // >= 512 for 10-bit counter
    }

    // SRRIP insertion: RRPV = MAX-1 (long re-reference)
    inline void srripInsert(uint32_t id) {
        rrpv_array[id]    = static_cast<uint8_t>(MAX_VALUE - 1);
        just_inserted[id] = 1;
    }

    // BRRIP insertion: mostly RRPV=MAX (distant),
    // occasionally RRPV=MAX-1 (long). Epsilon = 1/32 as per paper.
    inline void brripInsert(uint32_t id) {
        if ((brripCtr++ & 0x1F) == 0) {  // 1 out of 32 chance
            rrpv_array[id] = static_cast<uint8_t>(MAX_VALUE - 1);
        } else {
            rrpv_array[id] = static_cast<uint8_t>(MAX_VALUE);
        }
        just_inserted[id] = 1;
    }

public:
    DRRIPReplPolicy(uint32_t _numLines, uint32_t _ways, uint32_t _MAX_VALUE)
        : rrpv_array(nullptr),
          just_inserted(nullptr),
          numLines(_numLines),
          MAX_VALUE(_MAX_VALUE),
          ways(_ways),
          numSets(_numLines / _ways),
          psel(0),
          pselMax((1u << 10) - 1),    // 10-bit counter: 0..1023
          brripCtr(0) {

        assert(numLines > 0 && "numLines must be positive");
        assert(ways > 0 && "ways must be positive");
        assert(numLines % ways == 0 && "numLines must be divisible by ways");
        assert(MAX_VALUE >= 2 && "RRIP requires MAX_VALUE >= 2 for proper operation");
        assert(numSets >= 64 && "DRRIP requires at least 64 sets for set dueling (32 SRRIP + 32 BRRIP monitors)");

        rrpv_array    = gm_calloc<uint8_t>(numLines);
        just_inserted = gm_calloc<uint8_t>(numLines);

        // Cold-start: initialize all lines to MAX (distant re-reference)
        for (uint32_t i = 0; i < numLines; i++) {
            rrpv_array[i]    = static_cast<uint8_t>(MAX_VALUE);
            just_inserted[i] = 0;
        }

        // Start PSEL at neutral position (middle of range) to avoid initial bias
        psel = pselMax >> 1;  // 512 for 10-bit counter
    }

    ~DRRIPReplPolicy() override {
        gm_free(rrpv_array);
        gm_free(just_inserted);
    }

    // On access: distinguish first access after fill vs. true hit
    void update(uint32_t id, const MemReq* /*req*/) override {
        assert(id < numLines);

        if (just_inserted[id]) {
            // Access immediately after insertion; keep insertion RRPV
            just_inserted[id] = 0;
            return;
        }

        // True hit: SRRIP-HP behavior (set RRPV to 0)
        rrpv_array[id] = 0;
    }

    // On replacement: use Set Dueling to decide insertion policy
    // Monitor sets update PSEL based on their misses
    // Follower sets use the policy favored by PSEL
    void replaced(uint32_t id) override {
        assert(id < numLines);
        uint32_t setIdx = getSetIdx(id);

        if (isSRRIPMon(setIdx)) {
            // SRRIP monitor had a miss → SRRIP performing poorly → 
            // decrement PSEL (shift toward BRRIP)
            pselDec();
            srripInsert(id);
        } else if (isBRRIPMon(setIdx)) {
            // BRRIP monitor had a miss → BRRIP performing poorly → 
            // increment PSEL (shift toward SRRIP)
            pselInc();
            brripInsert(id);
        } else {
            // Follower set: use whichever policy PSEL favors
            if (useSRRIPForFollowers()) {
                srripInsert(id);
            } else {
                brripInsert(id);
            }
        }
    }

    // Victim selection: identical to SRRIP
    // Search for RRPV == MAX; if none found, age all candidates and retry
    template <typename C>
    inline uint32_t rank(const MemReq* /*req*/, C cands) {
        for (;;) {
            bool any = false;

            // 1) Look for immediate victim (RRPV == MAX)
            for (auto ci = cands.begin(); ci != cands.end(); ci.inc()) {
                any = true;
                uint32_t id = *ci;
                assert(id < numLines);
                if (rrpv_array[id] == MAX_VALUE) {
                    return id;  // victim found
                }
            }
            assert(any && "DRRIP rank(): candidate set is empty");

            // 2) Age all candidates (saturate at MAX)
            for (auto ci = cands.begin(); ci != cands.end(); ci.inc()) {
                uint32_t id = *ci;
                assert(id < numLines);
                if (rrpv_array[id] < MAX_VALUE) {
                    ++rrpv_array[id];
                }
            }
            // Loop until some candidate reaches MAX
        }
    }

    DECL_RANK_BINDINGS;
};

#endif // RRIP_REPL_H_