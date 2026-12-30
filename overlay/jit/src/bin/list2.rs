fn main() {
    let a: Vec<String> = std::env::args().collect();
    let l: u32 = a[2].parse().unwrap();
    let (ram, hi) = ee_jit::disc2::image(&a[1], l).unwrap();
    for (a, b) in ee_jit::disc2::usa(&ram, l, hi).fns { println!("{a:x} {b:x}"); }
}
