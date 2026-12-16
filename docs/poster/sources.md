# Where every number in the poster texts comes from

Check this table before changing a number in `abstract.md` or `extended_abstract.md`. Sections refer
to `eval/RESULTS.md` (regenerate with `python3 eval/report.py`). Word counts (2026-12-15, after adding the all-cpu baseline): abstract
237 (`wc -w`; 249 when hyphens and slashes split words); extended abstract 966 with title and
references (999 split). T4 GPU misses are framed as future work, not a limitation (mentor, 2026-12-15). The call does not say whether references count, so the total stays under 1000
either way.

| claim | value | source |
|---|---|---|
| M4 PolyBench geomean, T10: P05 / Polly / GCC / every SAFE loop | 2.08 / 2.62 / 0.98 / 1.37 | RESULTS §1 "Over all kernels" (`eval/polybench/results/m4-large.csv`, tool of 2026-11-20; the current tool measured 2.24x in RESULTS §5, without Polly) |
| M4: P05 bit-identical on 30; Polly not exact on 5 | `=` column; polly `~` on gesummv, syrk, cholesky, lu, `X` on ludcmp | RESULTS §1 per-kernel table (5 of the 30 have no P05 pragma) |
| M4: P05 right on 27 of 30 at T10 | 27 | RESULTS §1 "decision vs measured best" (`summarize.py`: within 10% of min(clang-seq, p05-all)) |
| T4 per kernel: durbin naive 0.013 (77x loss), all-cpu 0.17; heat-3d naive 0.22 / P05 2.41; mvt naive 4.10 / P05 1.78 | | `baseline-t4.csv`, seq time / variant time |
| T4: naive > 1.1x P05 on 9 kernels (texts say "by >10%"; without a threshold naive is faster on 12) (covariance, 2mm, 3mm, mvt, gemver, symm, syrk, trmm, adi); P05 GPU launches only on 2mm, 3mm | | `baseline-t4.csv` (`gpu_launches` column) |
| T4 figure (`figures/t4.pdf`, `figures.py` t4()) | three strategies per kernel | `baseline-t4.csv` since 2026-12-15 (was `ablation-t4.csv`: 1.40 / 0.91, 74x, 11 kernels; same ranking, Kaggle noise ~12 % per kernel) |
| T4 same session: P05 / every SAFE loop threaded / offload every SAFE loop | 1.41 / 1.20 / 0.90 | `eval/polybench/results/baseline-t4.csv` (Kaggle T4, 2026-12-15; rewrites embedded by `make_gpu_notebook.py --baseline` at 73a4fbb; `-callee-trips` leaves PolyBench byte-identical), geomean of seq time / variant time; it reproduces the ablation run's 1.40 / 0.91 |
| T4 ludcmp 2.42e-9; exact with `-Mvect=noassoc` | | RESULTS §2; NOTES.md (fp_diag, 5f8fa35) |
| XSBench 4 of the expert's 5 `parallel for`; 0.95-0.99 on 4 configs; opt1 0.35-0.52 | | RESULTS §3 xsbench (`coverage.txt` counts `parallel for` constructs; the task sort is not one) |
| CoMD (always -whole-program in `eval/comd/run.py`) 9/15 with -fp-reductions, 6/15 without; LJ 0.94-0.95 with fp; EAM 0.25-0.36 | | RESULTS §3 comd (`eval/comd/results/m4.csv`, re-timed 2026-12-16 with `-row-args`, load 3-5 as before; was 7/15, 4/15, 0.89-0.91, 0.23-0.35); without -whole-program: 3 (5 with fp), coverage.md |
| Output checks: PolyBench exact `%a`; XSBench checksum; CoMD energies to 1e-9 | | `eval/polybench/`, `eval/xsbench/run.py`, `eval/comd/run.py` docstrings |
| Archer + exact: P05 0 wrong / 53 groups; OMPar 48% / 36%; gpt-oss-120b 15% | rate = wrong / (wrong + correct), as `eval/llm_baseline/summarize.py` defines it (nested-wrong, fp-sensitive and non-compiling groups are outside it, which favours OMPar: over all groups OMPar-long is 61/138 = 44%) | RESULTS §8. MEDIUM, P05 with `-policy all-cpu -cpu-branches=off`; exact outputs at 2/8/16 threads, Archer at 4; P05 rows from tool 284222f (2026-11-20), not re-run since |
| ipa=coarse: XSBench expert 4 -> 0 | | RESULTS §4 static ablations |
| iter-locals off: XSBench 1 of 5, 0.16-0.34 of expert | | RESULTS §4 / §5 (loaded machine, load 2.3-2.6) |
| all rules off: expert XSBench 4 -> 0, CoMD+fp 9 -> 2 (7 -> 2 before -row-args, 2026-12-16) | | RESULTS §4 ("all rules off" row; `-row-args=off` is in it) |
| symbolic-trips off: M4 2.24x -> 1.05x (current tool, T10) | | RESULTS §5 (`timing-m4.md`) |

## Figures

`python3 docs/poster/figures.py` (needs matplotlib) draws `figures/apps`, `figures/t4` and
`figures/correctness` (.svg, .png, .pdf) from the same committed files.

## Draft poster

`cd docs/poster && tectonic poster.tex` (Tectonic: `brew install tectonic`) -> `poster.pdf`, A0
portrait (841 x 1189 mm). The code panel's listings are in `listings/`, cut from
`example/report-kaggle-t4.txt` and `example/example.omp.c` (made by
`build/p05tool -rewrite -machine=machine/kaggle-t4.json example.c`); the emitted guard is abridged
to `<y, x apart>`. Author, affiliation (NITK) and email filled in 2026-12-15. The comparison table's
dagger cell (AutoPar, iPat/OMP) is still [verify] in `docs/related_work.md`; the other related-work
cells come from the full papers, read 2026-12-15 (sections cited there).

## References

Cetus, AutoPar, iPat/OMP, Par4All/PIPS, PPCG, Polly-ACC, OpenMP Advisor, COMPOFF and OMPar are checked
in `docs/related_work.md`. Two were added for the poster; checked 2026-12-15:
- Archer: S. Atzeni, G. Gopalakrishnan, Z. Rakamarić, D. H. Ahn, I. Laguna, M. Schulz, G. L. Lee,
  J. Protze, M. S. Müller, "ARCHER: Effectively Spotting Data Races in Large OpenMP Applications",
  IPDPS 2016, pp. 53–62, doi:10.1109/IPDPS.2016.68 (RWTH publications record, researchr).
- XSBench: J. R. Tramm, A. R. Siegel, T. Islam, M. Schulz, "XSBench - The Development and
  Verification of a Performance Abstraction for Monte Carlo Reactor Analysis", PHYSOR 2014, Kyoto
  (as cited in a Springer LNCS reference list; no DOI for the PHYSOR paper).

## Claims deliberately not made

- No "within x% of expert" over both applications: CoMD EAM is 0.25-0.36 of expert.
- No novelty claim for the summaries alone: PIPS's convex array regions (1996) are call-site-translated
  summaries too. The texts claim the combination (calibrated three-way choice, run-time guards and
  overlap checks, standard OpenMP output, expert comparison). PIPS's offload test (§4.1 of the IMPACT
  2011 paper) is "described"; the poster's "GPU or not: asymptotic" is that description, not a claim
  that Par4All ships it.
- T4 all-cpu baseline (`eval/colab/baseline_t4.ipynb`, one session with seq, seq-mp, gated, naive):
  threading every SAFE loop gives 1.20x against P05's 1.41x. It is faster than P05 by >= 1.1x on 5
  kernels (doitgen, symm, syrk, gramschmidt, adi: the strided mispredictions) and slower by >= 1.1x on
  8 (2mm and 3mm, where P05 uses the GPU, plus correlation, covariance, atax, syr2k, durbin, jacobi-1d).
  P05 slows atax, lu, ludcmp and jacobi-1d by 0.75-0.88x, as `seq-mp` (sequential built with `-mp`)
  does on lu (0.75x) and jacobi-1d (0.77x): nvc's OpenMP build, not P05's choices. The extended
  abstract dropped the regret sentence (1.09 vs 1.68, RESULTS §7) to make room.
- Polly is not called wrong: four of its five differences are within tolerance (`~`), one differs.
- Related-work claims marked [verify] in `docs/related_work.md` are not used, except those taken from
  abstracts (OpenMP Advisor: trained on the target).
- PolyBench offers no interprocedural test (its kernels make no calls; `-ipa=coarse` changes nothing
  there), so the case for the summaries rests on XSBench and CoMD.
- Fact-check 2026-12-15 (second review, every number recomputed from raw files, ~75 claims): no number
  contradicted. Fixed: ">10%" on the 9 T4 kernels; "no wrong parallelization found", "53 PolyBench
  pragma groups"; PIPS "describes" gating; table footnote (only Cetus, PIPS, Polly-ACC read in full;
  iPat/OMP interactive); PIPS output includes OpenMP; GCC 30/30 exact vs gcc -O3; "every rule beyond
  the core tests" (all-rules-off includes -ipa=coarse); ludcmp 2-5e-9; report lines 8:3/12:3 match the
  listing; references added (Polly PPL 2012, PolyBench/C Pouchet & Yuki 2016, CoMD ExMatEx, gpt-oss
  model card arXiv:2508.10925, OMPar arXiv:2409.14771); gpt-oss-120b named (116.8B parameters).
  symm under offload-everything is within 2.2e-16 (tolerance): now named in the exactness exception.
