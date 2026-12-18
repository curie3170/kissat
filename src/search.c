#include "search.h"
#include "analyze.h"
#include "bump.h"
#include "classify.h"
#include "decide.h"
#include "eliminate.h"
#include "inline.h"
#include "internal.h"
#include "logging.h"
#include "lucky.h"
#include "preprocess.h"
#include "print.h"
#include "probe.h"
#include "propsearch.h"
#include "reduce.h"
#include "reluctant.h"
#include "reorder.h"
#include "rephase.h"
#include "report.h"
#include "restart.h"
#include "terminate.h"
#include "trail.h"
#include "walk.h"
#include "inlineheap.h"

#include <inttypes.h>
#include <string.h>
// ---- Load decision ----
static void kissat_load_decision_list(kissat *solver, const char *path) {
  solver->decision_list = 0;
  solver->decision_len = 0;
  solver->decision_pos = 0;
  solver->decision_active = false;
  FILE *f = fopen(path, "r");
  //if (!f) return;
  if (!f) {
  kissat_message(solver, "could not open decision list file '%s'", path);
  return;
  }

  size_t cap = 256, size = 0;
  unsigned *tmp = malloc(cap * sizeof(unsigned));
  if (!tmp) { fclose(f); return; }

  unsigned idx;
  while (fscanf(f, "%u", &idx) == 1) {
    if (!idx || idx >= SIZE_STACK (solver->import)) continue;
    struct import *entry = &PEEK_STACK (solver->import, idx);
    if (!entry->imported || entry->eliminated) continue;
    idx = IDX (entry->lit);
    if (idx >= (unsigned) solver->vars) continue;
    if (size == cap) {
      cap *= 2;
      unsigned *n = realloc(tmp, cap * sizeof(unsigned));
      if (!n) break;
      tmp = n;
    }
    tmp[size++] = idx;
  }
  fclose(f);

  if (!size) { free(tmp); return; }

  solver->decision_list = kissat_malloc(solver, size * sizeof(unsigned));
  memcpy(solver->decision_list, tmp, size * sizeof(unsigned));
  free(tmp);

  solver->decision_len = (unsigned) size;
  solver->decision_pos = 0;


// --- Increase VSIDS scores for top 50 decision variables ---
  unsigned count = 0;
  heap *scores = &solver->scores; 

  for (unsigned i = 0; i < solver->decision_len && count < 50; i++) {
    unsigned idx = solver->decision_list[i];
    
    if (idx < (unsigned) solver->vars) {
      // 1. Direcly put 10000 to the score array
      scores->score[idx] = 10000.0;

      // 2. Check if the variable is currently in the heap and adjust its position
      if (kissat_heap_contains (scores, idx)) {
          // The score has changed, so bubble it up in the heap
          // This function is the most suitable for Kissat's inline heap structure.
          kissat_bubble_up (solver, scores, idx); 
      } else {
          // 
          kissat_push_heap (solver, scores, idx);
      }
      count++;
    }
  }
  
  // print which variables were prioritized
  kissat_message (solver, "assigned 10000.0 VSIDS score to top %u variables", count);
  char list_buffer[512] = {0};
  int offset = 0;

  for (unsigned i = 0; i < count; i++) {
    int written = snprintf (list_buffer + offset, sizeof (list_buffer) - offset, 
                            "%u ", solver->decision_list[i]);
    if (written > 0 && (size_t)(offset + written) < sizeof (list_buffer)) {
      offset += written;
    } else {
      snprintf (list_buffer + offset - 4, 4, "...");
      break;
    }
  }
  kissat_message (solver, "prioritized variables: %s", list_buffer);

  // resort heap after bulk score updates
  kissat_rescale_heap (solver, scores, 1.0);

  
  
  solver->decision_len = (unsigned) size;
  solver->decision_pos = 0;
}

static void init_tiers (kissat *solver) {
  for (unsigned stable = 0; stable != 2; stable++) {
    if (!solver->tier1[stable]) {
      assert (!solver->tier2[stable]);
      solver->tier1[stable] = GET_OPTION (tier1);
      solver->tier2[stable] = GET_OPTION (tier2);
      if (solver->tier2[stable] <= solver->tier1[stable])
        solver->tier2[stable] = solver->tier1[stable];
      LOG ("initialized tier1[%u] glue to %u", stable,
           solver->tier1[stable]);
      LOG ("initialized tier2[%u] glue to %u", stable,
           solver->tier2[stable]);
      if (!solver->limits.glue.interval)
        solver->limits.glue.interval = 2;
    }
  }
}

static void start_search (kissat *solver) {
  START (search);
  INC (searches);

  bool stable = (GET_OPTION (stable) == 2);

  solver->stable = stable;
  kissat_phase (solver, "search", GET (searches),
                "initializing %s search after %" PRIu64 " conflicts",
                (stable ? "stable" : "focus"), CONFLICTS);

  kissat_init_averages (solver, &AVERAGES);

  kissat_classify (solver);

  if (solver->stable) {
    kissat_init_reluctant (solver);
    kissat_update_scores (solver);
  }

  init_tiers (solver);

  kissat_init_limits (solver);

  unsigned seed = GET_OPTION (seed);
  solver->random = seed;
  LOG ("initialized random number generator with seed %u", seed);

#ifndef QUIET
  limits *limits = &solver->limits;
  limited *limited = &solver->limited;
  if (!limited->conflicts && !limited->decisions)
    kissat_very_verbose (solver, "starting unlimited search");
  else if (limited->conflicts && !limited->decisions)
    kissat_very_verbose (
        solver, "starting search with conflicts limited to %" PRIu64,
        limits->conflicts);
  else if (!limited->conflicts && limited->decisions)
    kissat_very_verbose (
        solver, "starting search with decisions limited to %" PRIu64,
        limits->decisions);
  else
    kissat_very_verbose (
        solver,
        "starting search with decisions limited to %" PRIu64
        " and conflicts limited to %" PRIu64,
        limits->decisions, limits->conflicts);
  if (stable) {
    START (stable);
    REPORT (0, '[');
  } else {
    START (focused);
    REPORT (0, '{');
  }
#endif
}

static void stop_search (kissat *solver) {
  if (solver->limited.conflicts) {
    LOG ("reset conflict limit");
    solver->limited.conflicts = false;
  }

  if (solver->limited.decisions) {
    LOG ("reset decision limit");
    solver->limited.decisions = false;
  }

  if (solver->termination.flagged) {
    kissat_very_verbose (solver, "termination forced externally");
    solver->termination.flagged = 0;
  }

  if (solver->stable) {
    REPORT (0, ']');
    STOP (stable);
    solver->stable = false;
  } else {
    REPORT (0, '}');
    STOP (focused);
  }
  STOP (search);
}

static void report_search_result (kissat *solver, int res) {
#ifndef QUIET
  LOG ("search result %d", res);
  char type = (res == 10 ? '1' : res == 20 ? '0' : '?');
  REPORT (0, type);
#else
  (void) solver, (void) res;
#endif
}

static void iterate (kissat *solver) {
  assert (solver->iterating);
  solver->iterating = false;
  REPORT (0, 'i');
}

static bool conflict_limit_hit (kissat *solver) {
  if (!solver->limited.conflicts)
    return false;
  if (solver->limits.conflicts > solver->statistics.conflicts)
    return false;
  kissat_very_verbose (
      solver, "conflict limit %" PRIu64 " hit after %" PRIu64 " conflicts",
      solver->limits.conflicts, solver->statistics.conflicts);
  return true;
}

static bool decision_limit_hit (kissat *solver) {
  if (!solver->limited.decisions)
    return false;
  if (solver->limits.decisions > solver->statistics.decisions)
    return false;
  kissat_very_verbose (
      solver, "decision limit %" PRIu64 " hit after %" PRIu64 " decisions",
      solver->limits.decisions, solver->statistics.decisions);
  return true;
}

static bool searching (kissat *solver) {
  if (!kissat_propagated (solver))
    return true;
  if (!GET_OPTION (probeinit))
    return true;
  if (!GET_OPTION (eliminateinit))
    return true;
  if (conflict_limit_hit (solver))
    return false;
  return true;
}

int kissat_search (kissat *solver) {
  REPORT (0, '*');
  int res = 0;
  if (solver->inconsistent)
    res = 20;
  // Map original DIMACS variables while preserving the fork's other behavior.
  if (!solver->initphases_applied && solver->init_phase_path) {
    const unsigned n = solver->vars;
    const unsigned external_n = SIZE_STACK (solver->import) ? SIZE_STACK (solver->import) - 1 : 0;
    value *external_phases = kissat_calloc (solver, external_n, sizeof (value));
    value *internal_phases = kissat_calloc (solver, n, sizeof (value));
    if (read_init_phase_file_binary (solver, solver->init_phase_path, external_phases, external_n)) {
      for (unsigned ext = 1; ext <= external_n; ext++) {
        struct import *entry = &PEEK_STACK (solver->import, ext);
        if (!entry->imported || entry->eliminated) continue;
        const unsigned idx = IDX (entry->lit);
        value phase = external_phases[ext - 1];
        if (entry->lit & 1) phase = -phase;
        internal_phases[idx] = phase;
      }
      kissat_load_initial_phases_binary (solver, internal_phases);
      // Also initialize saved phases once (not forced): focused mode decides
      // with saved phases, so target/best alone are often overwritten unused.
      for (unsigned idx = 0; idx < n; idx++)
        if (internal_phases[idx])
          solver->phases.saved[idx] = internal_phases[idx];
      solver->initphases_applied = true;
      kissat_save_best_phases (solver);
      kissat_save_target_phases (solver);
      kissat_set_option(solver, "phases", 1); // retained verbatim from original fork
    }
    kissat_free (solver, external_phases, external_n * sizeof (value));
    kissat_free (solver, internal_phases, n * sizeof (value));
  }

  // ---- Load decision phases ----
  if (solver->decision_path && !solver->decision_list) {
    kissat_load_decision_list(solver, solver->decision_path);
    solver->decision_active = (solver->decision_list != NULL);
  }
  // -------------------------------------------------------

  if (!res && GET_OPTION (luckyearly))
    res = kissat_lucky (solver);
  if (!res && kissat_preprocessing (solver))
    res = kissat_preprocess (solver);
  if (!res && GET_OPTION (luckylate))
    res = kissat_lucky (solver);
  if (!res)
    kissat_classify (solver);
  if (!res && searching (solver)) {
    start_search (solver);
    while (!res) {
      clause *conflict = kissat_search_propagate (solver);
      if (conflict)
        res = kissat_analyze (solver, conflict);
      else if (solver->iterating)
        iterate (solver);
      else if (!solver->unassigned)
        res = 10;
      else if (TERMINATED (search_terminated_1))
        break;
      else if (kissat_reducing (solver))
        res = kissat_reduce (solver);
      else if (kissat_switching_search_mode (solver))
        kissat_switch_search_mode (solver);
      else if (kissat_restarting (solver))
        kissat_restart (solver);
      else if (kissat_reordering (solver))
        kissat_reorder (solver);
      else if (kissat_rephasing (solver))
        kissat_rephase (solver);
      else if (kissat_probing (solver))
        res = kissat_probe (solver);
      else if (kissat_eliminating (solver))
        res = kissat_eliminate (solver);
      else if (conflict_limit_hit (solver))
        break;
      else if (decision_limit_hit (solver))
        break;
      else
        kissat_decide (solver);
    }
    stop_search (solver);
  }
  report_search_result (solver, res);
  return res;
}
