fn main() {
    let iso = std::env::var("ORACLE_ISO").unwrap();
    let (ram, f) = ee_jit::disc::front(&iso, false).unwrap();
    let w = |a: u32| u32::from_le_bytes(ram[a as usize..a as usize + 4].try_into().unwrap());
    let mut at = f[0].0 - 0x400;
    for r in &f {
        if r.0 > at && r.0 - at >= 64 && (at..r.0).step_by(4).filter(|a| w(*a) != 0).count() > 12 {
            println!("gap {at:x}..{:x} ({} words)", r.0, (r.0 - at) / 4);
        }
        at = at.max(r.1);
    }
}
