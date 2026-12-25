package web

import (
	"embed"
	"io/fs"
)

//go:embed static/*
var rawFS embed.FS

// StaticFS returns the embedded mobile web client filesystem rooted at static/.
func StaticFS() fs.FS {
	sub, err := fs.Sub(rawFS, "static")
	if err != nil {
		panic(err)
	}
	return sub
}
