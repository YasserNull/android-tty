pub mod display;
pub mod input;
pub mod linux;
pub mod safety;
pub mod sha256;

pub const BASE: &str = "/dualboot";
pub const HEARTBEAT_FD: i32 = 3;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Choice {
    Recovery,
    Tty,
}

pub struct Menu {
    pub selected: Choice,
    pub deadline: std::time::Instant,
}
impl Menu {
    pub fn new(now: std::time::Instant) -> Self {
        Self {
            selected: Choice::Recovery,
            deadline: now + std::time::Duration::from_secs(10),
        }
    }
    pub fn action(&mut self, action: input::Action, now: std::time::Instant) -> Option<Choice> {
        if now >= self.deadline {
            return Some(Choice::Recovery);
        }
        match action {
            input::Action::Emergency => Some(Choice::Recovery),
            input::Action::Previous | input::Action::Next => {
                self.selected = if self.selected == Choice::Recovery {
                    Choice::Tty
                } else {
                    Choice::Recovery
                };
                None
            }
            input::Action::Confirm => Some(self.selected),
            input::Action::Touch(row) if row < 2 => Some(if row == 0 {
                Choice::Recovery
            } else {
                Choice::Tty
            }),
            _ => None,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::{Duration, Instant};
    #[test]
    fn menu_default_navigation_touch_emergency_and_deadline() {
        let now = Instant::now();
        let mut m = Menu::new(now);
        assert_eq!(m.selected, Choice::Recovery);
        assert_eq!(m.action(input::Action::Next, now), None);
        assert_eq!(m.selected, Choice::Tty);
        assert_eq!(m.action(input::Action::Confirm, now), Some(Choice::Tty));
        assert_eq!(m.action(input::Action::Previous, now), None);
        assert_eq!(
            m.action(input::Action::Confirm, now),
            Some(Choice::Recovery)
        );
        assert_eq!(m.action(input::Action::Touch(1), now), Some(Choice::Tty));
        assert_eq!(
            m.action(input::Action::Touch(0), now),
            Some(Choice::Recovery)
        );
        assert_eq!(
            m.action(input::Action::Emergency, now),
            Some(Choice::Recovery)
        );
        assert_eq!(
            m.action(input::Action::Touch(1), now + Duration::from_secs(10)),
            Some(Choice::Recovery)
        );
    }
}
