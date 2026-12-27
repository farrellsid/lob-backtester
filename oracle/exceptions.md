# Frozen oracle exception classes (planner, 2026-07-03; plan §2)

Frozen before the first real run. Workers may not edit. An O1/O2/O3 violation that falls in one
of these classes is counted under its class; anything else is an engine bug or a misreading
until shown otherwise, and new classes found later are reported separately as post-hoc.

- **e1** price-to-comply or post-only orders displayed at one price but ranked at another.
- **e2** reserve-order replenishment, where a slice re-enters as a new add at the back.
- **e3** multi-message match events sharing one timestamp, where the book is transiently
  inconsistent mid-event.
- **e4** messages within the first second after a halt resumes.
