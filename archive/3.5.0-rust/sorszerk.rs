//! Sorszerkesztő az interaktív módhoz (függőség nélkül, termios-szal): kurzormozgatás,
//! előzmények (`~/.aurela_elozmeny`), a szokásos readline-billentyűk.

use std::io::Write;
use std::path::PathBuf;

#[repr(C)]
#[derive(Clone, Copy)]
struct Termios {
    c_iflag: u32,
    c_oflag: u32,
    c_cflag: u32,
    c_lflag: u32,
    c_line: u8,
    c_cc: [u8; 32],
    c_ispeed: u32,
    c_ospeed: u32,
}

extern "C" {
    fn tcgetattr(fd: i32, t: *mut Termios) -> i32;
    fn tcsetattr(fd: i32, mod_: i32, t: *const Termios) -> i32;
    fn read(fd: i32, buf: *mut std::ffi::c_void, n: usize) -> isize;
}

const ISIG: u32 = 0o1;
const ICANON: u32 = 0o2;
const ECHO: u32 = 0o10;
const IEXTEN: u32 = 0o100000;
const ICRNL: u32 = 0o400;
const IXON: u32 = 0o2000;
const VTIME: usize = 5;
const VMIN: usize = 6;
const ELOZMENY_MAX: usize = 1000;

/// Egy beolvasás eredménye.
pub enum Sor {
    Kesz(String),
    Megszakitva, // Ctrl+C
    Vege,        // Ctrl+D üres sorban
}

pub struct Sorszerk {
    elozmeny: Vec<String>,
    fajl: Option<PathBuf>,
}

/// Nyers mód a beolvasás idejére; a végén (pánikkor is) visszaáll.
struct Nyers(Termios);

impl Nyers {
    fn be() -> Option<Nyers> {
        let mut t = std::mem::MaybeUninit::<Termios>::zeroed();
        unsafe {
            if tcgetattr(0, t.as_mut_ptr()) != 0 {
                return None;
            }
            let regi = t.assume_init();
            let mut uj = regi;
            uj.c_lflag &= !(ICANON | ECHO | ISIG | IEXTEN);
            uj.c_iflag &= !(ICRNL | IXON);
            uj.c_cc[VMIN] = 1;
            uj.c_cc[VTIME] = 0;
            if tcsetattr(0, 0, &uj) != 0 {
                return None;
            }
            Some(Nyers(regi))
        }
    }
}

impl Drop for Nyers {
    fn drop(&mut self) {
        unsafe {
            tcsetattr(0, 0, &self.0);
        }
    }
}

fn bajt() -> Option<u8> {
    let mut b = [0u8; 1];
    match unsafe { read(0, b.as_mut_ptr().cast(), 1) } {
        1 => Some(b[0]),
        _ => None,
    }
}

/// Egy UTF-8 karakter a már beolvasott első bájttal.
fn karakter(elso: u8) -> Option<char> {
    let n = match elso {
        0x00..=0x7f => return Some(elso as char),
        0xc0..=0xdf => 1,
        0xe0..=0xef => 2,
        0xf0..=0xf7 => 3,
        _ => return None,
    };
    let mut v = vec![elso];
    for _ in 0..n {
        v.push(bajt()?);
    }
    std::str::from_utf8(&v).ok()?.chars().next()
}

impl Sorszerk {
    pub fn uj() -> Sorszerk {
        let fajl = std::env::var_os("HOME").map(|h| PathBuf::from(h).join(".aurela_elozmeny"));
        let elozmeny = fajl
            .as_ref()
            .and_then(|f| std::fs::read_to_string(f).ok())
            .map(|s| s.lines().map(|l| l.to_string()).collect())
            .unwrap_or_default();
        Sorszerk { elozmeny, fajl }
    }

    fn felvesz(&mut self, sor: &str) {
        if sor.trim().is_empty() || self.elozmeny.last().is_some_and(|u| u == sor) {
            return;
        }
        self.elozmeny.push(sor.to_string());
        if self.elozmeny.len() > ELOZMENY_MAX {
            self.elozmeny.remove(0);
        }
        if let Some(f) = &self.fajl {
            let _ = std::fs::write(f, self.elozmeny.join("\n") + "\n");
        }
    }

    fn rajzol(prompt: &str, sor: &[char], kurzor: usize) {
        let s: String = sor.iter().collect();
        let mut ki = format!("\r{}{}\x1b[K", prompt, s);
        let hatra = sor.len() - kurzor;
        if hatra > 0 {
            ki.push_str(&format!("\x1b[{}D", hatra));
        }
        print!("{}", ki);
        let _ = std::io::stdout().flush();
    }

    /// Egy sor beolvasása; `elotolt` a kezdő tartalom (pl. a blokk behúzása).
    pub fn olvas(&mut self, prompt: &str, elotolt: &str) -> Sor {
        let Some(_nyers) = Nyers::be() else {
            // nem terminál: sima olvasás
            print!("{}", prompt);
            let _ = std::io::stdout().flush();
            let mut s = String::new();
            return match std::io::stdin().read_line(&mut s) {
                Ok(0) | Err(_) => Sor::Vege,
                Ok(_) => Sor::Kesz(s.trim_end_matches(['\n', '\r']).to_string()),
            };
        };
        let mut sor: Vec<char> = elotolt.chars().collect();
        let mut kurzor = sor.len();
        let mut hely = self.elozmeny.len(); // az előzményben; len() = az éppen szerkesztett sor
        let mut mentett: Vec<char> = Vec::new();
        Self::rajzol(prompt, &sor, kurzor);
        loop {
            let Some(b) = bajt() else {
                println!("\r");
                return Sor::Vege;
            };
            match b {
                b'\r' | b'\n' => {
                    print!("\r\n");
                    let _ = std::io::stdout().flush();
                    let s: String = sor.iter().collect();
                    self.felvesz(&s);
                    return Sor::Kesz(s);
                }
                3 => {
                    print!("^C\r\n");
                    let _ = std::io::stdout().flush();
                    return Sor::Megszakitva;
                }
                4 => {
                    if sor.is_empty() {
                        print!("\r\n");
                        return Sor::Vege;
                    }
                    if kurzor < sor.len() {
                        sor.remove(kurzor);
                    }
                }
                127 | 8 => {
                    if kurzor > 0 {
                        kurzor -= 1;
                        sor.remove(kurzor);
                    }
                }
                b'\t' => {
                    for _ in 0..4 {
                        sor.insert(kurzor, ' ');
                        kurzor += 1;
                    }
                }
                1 => kurzor = 0,                 // Ctrl+A
                5 => kurzor = sor.len(),         // Ctrl+E
                2 => kurzor = kurzor.saturating_sub(1), // Ctrl+B
                6 => kurzor = (kurzor + 1).min(sor.len()), // Ctrl+F
                11 => sor.truncate(kurzor),      // Ctrl+K
                21 => {
                    // Ctrl+U
                    sor.drain(..kurzor);
                    kurzor = 0;
                }
                23 => {
                    // Ctrl+W: az előző szó törlése
                    let mut i = kurzor;
                    while i > 0 && sor[i - 1] == ' ' {
                        i -= 1;
                    }
                    while i > 0 && sor[i - 1] != ' ' {
                        i -= 1;
                    }
                    sor.drain(i..kurzor);
                    kurzor = i;
                }
                12 => print!("\x1b[H\x1b[2J"), // Ctrl+L
                16 | 14 => {
                    // Ctrl+P / Ctrl+N
                    self.lapoz(b == 16, &mut hely, &mut mentett, &mut sor, &mut kurzor);
                }
                0x1b => {
                    let Some(b1) = bajt() else { continue };
                    if b1 != b'[' && b1 != b'O' {
                        continue;
                    }
                    let mut param = String::new();
                    let veg = loop {
                        let Some(c) = bajt() else { break 0 };
                        if c.is_ascii_digit() || c == b';' {
                            param.push(c as char);
                        } else {
                            break c;
                        }
                    };
                    match (veg, param.as_str()) {
                        (b'A', _) => self.lapoz(true, &mut hely, &mut mentett, &mut sor, &mut kurzor),
                        (b'B', _) => self.lapoz(false, &mut hely, &mut mentett, &mut sor, &mut kurzor),
                        (b'C', "") => kurzor = (kurzor + 1).min(sor.len()),
                        (b'D', "") => kurzor = kurzor.saturating_sub(1),
                        (b'C', _) => {
                            // Ctrl+jobbra: a következő szó végére
                            while kurzor < sor.len() && sor[kurzor] == ' ' {
                                kurzor += 1;
                            }
                            while kurzor < sor.len() && sor[kurzor] != ' ' {
                                kurzor += 1;
                            }
                        }
                        (b'D', _) => {
                            while kurzor > 0 && sor[kurzor - 1] == ' ' {
                                kurzor -= 1;
                            }
                            while kurzor > 0 && sor[kurzor - 1] != ' ' {
                                kurzor -= 1;
                            }
                        }
                        (b'H', _) => kurzor = 0,
                        (b'F', _) => kurzor = sor.len(),
                        (b'~', "1" | "7") => kurzor = 0,
                        (b'~', "4" | "8") => kurzor = sor.len(),
                        (b'~', "3") => {
                            if kurzor < sor.len() {
                                sor.remove(kurzor);
                            }
                        }
                        _ => {}
                    }
                }
                b if b >= 0x20 => {
                    if let Some(c) = karakter(b) {
                        sor.insert(kurzor, c);
                        kurzor += 1;
                    }
                }
                _ => {}
            }
            Self::rajzol(prompt, &sor, kurzor);
        }
    }

    fn lapoz(&self, fel: bool, hely: &mut usize, mentett: &mut Vec<char>, sor: &mut Vec<char>, kurzor: &mut usize) {
        let n = self.elozmeny.len();
        if fel {
            if *hely == 0 {
                return;
            }
            if *hely == n {
                *mentett = sor.clone();
            }
            *hely -= 1;
            *sor = self.elozmeny[*hely].chars().collect();
        } else {
            if *hely >= n {
                return;
            }
            *hely += 1;
            *sor = if *hely == n { mentett.clone() } else { self.elozmeny[*hely].chars().collect() };
        }
        *kurzor = sor.len();
    }
}
