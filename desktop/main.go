package main

import (
	"embed"
	"io/fs"
	"log"

	"collisionbench/internal/desktop"
	"github.com/wailsapp/wails/v3/pkg/application"
)

//go:embed all:dist
var assets embed.FS

func main() {
	frontend, err := fs.Sub(assets, "dist")
	if err != nil {
		log.Fatal(err)
	}
	app := application.New(application.Options{
		Name:        "Collision Bench",
		Description: "Native mixed-shape collision benchmark",
		Services: []application.Service{application.NewServiceWithOptions(&desktop.Service{},
			application.ServiceOptions{Route: "/collision-frame"})},
		Assets: application.AssetOptions{Handler: application.AssetFileServerFS(frontend)},
		Mac:    application.MacOptions{ApplicationShouldTerminateAfterLastWindowClosed: true},
	})
	app.Window.NewWithOptions(application.WebviewWindowOptions{
		Title: "Collision Bench · Wails / Go", Width: 1320, Height: 900, MinWidth: 740, MinHeight: 680,
	})
	if err := app.Run(); err != nil {
		log.Fatal(err)
	}
}
