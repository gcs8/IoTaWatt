.PHONY: native contract fixtures

# Build only: contract.py runs the resulting host executable once per scenario.
native:
	PLATFORMIO_TEST_DIR="$(CURDIR)" pio test -d ../../Firmware -e native -f test_theme_contract --without-testing

contract: native
	python3 -B contract.py

fixtures: native
	python3 -B contract.py --update
