#[derive(Debug)]
pub enum MemoryError {
    Disabled,
    Conflict,
    Forbidden,
    InvalidPath,
    OverBudget,
    Unavailable,
    InvalidDocument,
    Busy,
}
