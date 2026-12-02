# Probes for rule S13

The programs used to find type errors that passed `check` before rule S13. `p*` and `g*` are
first and second rounds. Each wrong one passed `check` before S13 and is rejected now; the
right ones (`p24`, `g01` to `g06`, `g15`, `g16`, `g20`, `g21`) pass. `g14` was rejected by a
mistake in the match check (it didn't count `Ok(Some(n))` and `Ok(None)` as covering `Ok`);
since that was fixed it is rejected for its type error, `Err(e)` returning a `Text`.
