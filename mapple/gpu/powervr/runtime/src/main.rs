// SPDX-License-Identifier: GPL-3.0-or-later
use mapple_pvr_runtime::{open_driver, Renderer, Result};
use std::path::Path;
use std::process::ExitCode;

fn run() -> Result<()> {
    let mut args = std::env::args_os().skip(1);
    let operation = args
        .next()
        .ok_or("expected --enumerate, --check or --render, then driver path")?;
    let driver = args.next().ok_or("expected a Vulkan driver path")?;
    let render = operation == "--render";
    let check = operation == "--check";
    if args.next().is_some() || (!render && !check && operation != "--enumerate") {
        return Err("usage: mapple-pvr-runtime (--enumerate|--check|--render) DRIVER".into());
    }
    // SAFETY: the operator explicitly supplies the trusted Vulkan library for this process.
    let instance = unsafe { open_driver(Path::new(&driver)) }?;
    let devices = instance.physical_devices()?;
    if devices.is_empty() {
        return Err("the specified driver returned no physical devices".into());
    }
    for physical in devices {
        // SAFETY: the physical device belongs to this live instance.
        let properties = unsafe {
            instance
                .raw()
                .1
                .get_physical_device_properties(physical.raw())
        };
        let name = properties.device_name_as_c_str()?.to_string_lossy();
        println!(
            "{}: Vulkan {}.{}.{}",
            name,
            properties.api_version >> 22 & 127,
            properties.api_version >> 12 & 1023,
            properties.api_version & 4095
        );
        if check {
            physical.check()?;
            println!("physical device meets the runtime requirements; no logical device opened");
        }
        if render {
            let renderer = Renderer::new(&physical)?;
            for rgba in [[0, 0, 255, 255], [255, 255, 0, 255]] {
                let bgra = [rgba[2], rgba[1], rgba[0], rgba[3]];
                renderer.clear_readback(64, 32, rgba, |bytes, stride| {
                    for (y, row) in bytes.chunks_exact(stride).enumerate() {
                        if let Some(x) = row[..64 * 4]
                            .chunks_exact(4)
                            .position(|actual| actual != bgra)
                        {
                            return Err(format!(
                                "BGRA pixel ({x},{y}): expected {bgra:?}, got {:?}",
                                &row[x * 4..x * 4 + 4]
                            )
                            .into());
                        }
                    }
                    Ok(())
                })?;
                println!("BGRA {bgra:?}: all 2048 pixels matched");
            }
        }
    }
    Ok(())
}

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("{error}");
            ExitCode::FAILURE
        }
    }
}
