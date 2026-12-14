./: {*/ -build/} doc{README.md} legal{LICENSE.md} manifest

# Don't install tests and benchmarks.
#
tests/:      install = false
benchmarks/: install = false
