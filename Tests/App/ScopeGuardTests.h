#pragma once

// ScopeGuard: the undo action runs once on a throw and on an early return, never after Dismiss, before the objects
// declared ahead of the guard end; and the two-container rollback the text layout cache uses keeps both in step.
int TestScopeGuard();
