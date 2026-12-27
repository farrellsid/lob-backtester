"""Analysis modules for the lob-backtester (run as `python3 -m analysis.<module>`).

Every module here reads counts produced by the C++ apps under `data/processed/` and writes
published artifacts under `results/`. Publishing rule (PREREG.md): counts and aggregates only
-- no prices, no book states, no real-derived fixtures.
"""
