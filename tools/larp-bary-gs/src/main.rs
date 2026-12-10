//! `larp-bary-gs <vs.dxil> <ps.dxil> <out.dxil> [mode]`: LARP's barycentrics emulation geometry shader for a
//! vertex/pixel pair, for meshemu's emulated mesh pipelines on GPUs without SV_Barycentrics (Pascal). The GS
//! takes the VS outputs at their registers and gives the PS its inputs at its registers, LARPBARY included.

use std::process::ExitCode;

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().collect();
    if args.len() < 4 {
        eprintln!("usage: larp-bary-gs <vs.dxil> <ps.dxil> <out.dxil> [mode]");
        return ExitCode::from(2);
    }
    let mode: u8 = args.get(4).and_then(|m| m.parse().ok()).unwrap_or(2);
    let read = |p: &str| std::fs::read(p).map_err(|e| format!("{p}: {e}"));
    let result = (|| -> Result<Vec<u8>, String> {
        let vs = read(&args[1])?;
        let ps = read(&args[2])?;
        larp_shader::emit::barycentrics_emulation_gs(&vs, Some(&ps), mode).map_err(|e| e.to_string())
    })();
    match result {
        Ok(gs) => match std::fs::write(&args[3], &gs) {
            Ok(()) => ExitCode::SUCCESS,
            Err(e) => {
                eprintln!("{}: {e}", args[3]);
                ExitCode::from(1)
            }
        },
        Err(e) => {
            eprintln!("{e}");
            ExitCode::from(1)
        }
    }
}
