package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"os"

	"collisionbench/internal/physics"
)

func main() {
	config := physics.DefaultConfig()
	flag.IntVar(&config.Entities, "entities", config.Entities, "number of bodies")
	flag.IntVar(&config.Steps, "steps", config.Steps, "measured physics steps")
	flag.IntVar(&config.Warmup, "warmup", config.Warmup, "warm-up physics steps")
	flag.IntVar(&config.Workers, "workers", config.Workers, "requested workers")
	flag.Parse()
	if flag.NArg() != 0 {
		fmt.Fprintln(os.Stderr, "use --help for valid benchmark flags and ranges")
		os.Exit(2)
	}
	result, err := physics.Measure(config)
	if err == nil {
		err = json.NewEncoder(os.Stdout).Encode(result)
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(2)
	}
}
