# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kairos Rails Contributors

.PHONY: verify test clean

verify:
	bash scripts/verify_all.sh

test:
	node --test test/*.test.mjs
	python3 -B -m unittest discover -s python -p 'test_*.py' -v
	cd go && go test -race -count=1 ./...

clean:
	rm -rf python/__pycache__ *.tgz
