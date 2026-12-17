use classbridge::{Client, Options, room::Command};
use std::{
    io::{self, BufRead},
    path::PathBuf,
};

fn main() -> anyhow::Result<()> {
    let args: Vec<String> = std::env::args().collect();
    if args.len() != 3 {
        anyhow::bail!("参数：classbridge-probe <teacher|student> <部署配置路径>");
    }
    let client = Client::new(Options {
        role: args[1].clone(),
        deployment_file: PathBuf::from(&args[2]),
    })?;
    for line in io::stdin().lock().lines() {
        let line = line?;
        if line == "status" {
            println!("{}", serde_json::to_string(&client.snapshot())?);
        } else {
            match serde_json::from_str::<Command>(&line)
                .map_err(anyhow::Error::from)
                .and_then(|c| client.command(c))
            {
                Ok(()) => println!("{{\"ok\":true}}"),
                Err(e) => println!(
                    "{}",
                    serde_json::json!({"ok":false,"error":format!("{e:#}")})
                ),
            }
        }
    }
    Ok(())
}
