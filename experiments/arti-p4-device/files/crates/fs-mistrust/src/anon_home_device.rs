//! Path formatting for the path-free offline laboratory. Never discover a home
//! directory or reveal a caller-supplied path when formatting an error.

use extend::ext;
use std::{fmt, marker::PhantomData, path::Path};

/// Path diagnostic extension matching the filesystem profile's public API.
#[ext]
pub impl Path {
    /// Represent this path with a fixed, fully redacted diagnostic marker.
    fn anonymize_home(&self) -> AnonHomePath<'_> {
        AnonHomePath(PhantomData)
    }
}

/// Redacted diagnostic value. Its representation contains no path bytes.
#[derive(Clone, Debug)]
pub struct AnonHomePath<'a>(PhantomData<&'a Path>);

impl fmt::Display for AnonHomePath<'_> {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str("<redacted path>")
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn device_diagnostics_redact_all_paths() {
        for input in ["/private/secret", "relative/secret", "~/secret"] {
            let redacted = Path::new(input).anonymize_home();
            assert_eq!(redacted.to_string(), "<redacted path>");
            assert!(!format!("{redacted:?}").contains("secret"));
        }
    }
}
