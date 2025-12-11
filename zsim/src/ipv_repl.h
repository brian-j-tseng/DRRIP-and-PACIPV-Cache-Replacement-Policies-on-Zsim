#ifndef IPV_REPL_H_
#define IPV_REPL_H_

#include <cstdint>
#include <cassert>
#include "repl_policies.h"


class PACIPVReplPolicy : public ReplPolicy {
protected:
    // Per-line state
    uint8_t*  rrpv_array;     // RRPV for each line (0..MAX_VALUE)
    uint8_t*  just_inserted;  // 1 if line was just inserted on a miss, else 0

    uint32_t  numLines;       // total number of lines
    uint32_t  MAX_VALUE;      // max RRPV (typically 3 for 2-bit RRIP)
    uint32_t  ways;           // associativity (for information / debugging)

    // Static IPV tables (length = 5: 4 for promotion, 1 for insertion)
    //   demandIPV[p]   : new RRPV when a demand hit occurs on a line with RRPV=p
    //   prefetchIPV[p] : new RRPV when a prefetch hit occurs on a line with RRPV=p
    //   demandIPV[4]   : insertion RRPV for demand miss
    //   prefetchIPV[4] : insertion RRPV for prefetch miss
    uint8_t demandIPV[5];
    uint8_t prefetchIPV[5];

    inline bool isPrefetch(const MemReq* req) const {
        (void)req;
        return req && req->is(MemReq::PREFETCH);
        // return false;  // uncomment this for debugging if needed
    }

public:
    // Disable copy
    PACIPVReplPolicy(const PACIPVReplPolicy&)            = delete;
    PACIPVReplPolicy& operator=(const PACIPVReplPolicy&) = delete;
    PACIPVReplPolicy(PACIPVReplPolicy&&)                 = delete;
    PACIPVReplPolicy& operator=(PACIPVReplPolicy&&)      = delete;

    // Constructor:
    //   _numLines : total LLC cache lines
    //   _ways     : associativity
    //   _MAX_VALUE: max RRPV value (default = 3)
    explicit PACIPVReplPolicy(uint32_t _numLines, uint32_t _ways, uint32_t _MAX_VALUE = 3)
        : rrpv_array(nullptr),
          just_inserted(nullptr),
          numLines(_numLines),
          MAX_VALUE(_MAX_VALUE),
          ways(_ways)
    {
        assert(numLines > 0);
        assert(MAX_VALUE >= 1);
        assert(ways > 0);
        assert(numLines % ways == 0); // makes sure sets divide evenly

        // Allocate per-line arrays.
        rrpv_array    = gm_calloc<uint8_t>(numLines);
        just_inserted = gm_calloc<uint8_t>(numLines);

        // At cold start, make every line look "old" (MAX_VALUE).
        for (uint32_t i = 0; i < numLines; ++i) {
            rrpv_array[i]    = static_cast<uint8_t>(MAX_VALUE);
            just_inserted[i] = 0;
        }

        // Default PACIPV tables (from the paper's CVP training results).
        //   demandIPV   = [0,1,1,0,3]
        //   prefetchIPV = [0,1,0,0,3]
        demandIPV[0] = 0;
        demandIPV[1] = 1;
        demandIPV[2] = 1;
        demandIPV[3] = 0;
        demandIPV[4] = 3;

        prefetchIPV[0] = 0;
        prefetchIPV[1] = 1;
        prefetchIPV[2] = 0;
        prefetchIPV[3] = 0;
        prefetchIPV[4] = 3;
    }

    ~PACIPVReplPolicy() override {
        gm_free(rrpv_array);
        gm_free(just_inserted);
    }

    // If just_inserted[id] == 1, treat it as an insertion
    // Otherwise:it's a normal hit, use the promotion table entry based on old RRPV.
    void update(uint32_t id, const MemReq* req) override {
        assert(id < numLines);
         // Case 1: this line was newly inserted by a miss.
        if (just_inserted[id]) {
            bool pf = isPrefetch(req);
            uint8_t insVal = pf ? prefetchIPV[4] : demandIPV[4];

            // Apply insertion RRPV (clamped to MAX_VALUE)
            rrpv_array[id] = (insVal <= MAX_VALUE) ? insVal
                                                   : static_cast<uint8_t>(MAX_VALUE);

            // Apply insertion RRPV (clamped to MAX_VALUE)
            just_inserted[id] = 0;
            return;
        }

        // Case 2: real hit → do promotion based on old RRPV.
        uint8_t oldVal = rrpv_array[id];
        if (oldVal > MAX_VALUE) oldVal = static_cast<uint8_t>(MAX_VALUE);

        bool pf = isPrefetch(req);
        uint8_t newVal = pf ? prefetchIPV[oldVal] : demandIPV[oldVal];
        if (newVal > MAX_VALUE) newVal = static_cast<uint8_t>(MAX_VALUE);

        rrpv_array[id] = newVal;
    }

    // On replacement, mark the line as just inserted.
    void replaced(uint32_t id) override {
        assert(id < numLines);

        rrpv_array[id]    = static_cast<uint8_t>(MAX_VALUE); // temporary placeholder
        just_inserted[id] = 1;
    }

    // victim selection logic follows the exact SRRIP procedure:
    template <typename C>
    inline uint32_t rank(const MemReq* /*req*/, C cands) {
        for (;;) {
            bool any = false;

            // First try to find a victim with RRPV == MAX_VALUE.
            for (auto ci = cands.begin(); ci != cands.end(); ci.inc()) {
                any = true;
                uint32_t id = *ci;
                assert(id < numLines);
                if (rrpv_array[id] == MAX_VALUE) {
                    return id;
                }
            }
            assert(any && "PACIPV rank(): candidate set is empty");

            // No immediate victim found → age all lines in the set.
            for (auto ci = cands.begin(); ci != cands.end(); ci.inc()) {
                uint32_t id = *ci;
                assert(id < numLines);
                if (rrpv_array[id] < MAX_VALUE) {
                    ++rrpv_array[id];
                }
            }
            
        }
    }

    DECL_RANK_BINDINGS;
};

#endif  // IPV_REPL_H_