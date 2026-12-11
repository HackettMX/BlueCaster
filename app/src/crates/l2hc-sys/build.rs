fn main() {
    for file in ["l2hc_native.c", "l2hc_native.h", "l2hc_tables.h"] {
        println!("cargo:rerun-if-changed=csrc/{file}");
    }
    let mut build = cc::Build::new();
    build.file("csrc/l2hc_native.c").opt_level(3);
    if build.get_compiler().is_like_msvc() {
        build.flag_if_supported("/std:c11");
    } else {
        build.flag_if_supported("-std=c11");
    }
    build.compile("bluecaster_l2hc");
    if std::env::var("CARGO_CFG_TARGET_FAMILY").as_deref() == Ok("unix") {
        println!("cargo:rustc-link-lib=m");
    }
}
