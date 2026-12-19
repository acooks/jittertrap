include ../make.config

MANPAGES = man/jt-server.8 man/jittertrap-cli.1

all:

clean:

test:
	true

.PHONY: check-install install
check-install:

install:
	umask 022 && for m in $(MANPAGES); do \
		install -D -m 0644 $$m $(DESTDIR)$(MANDIR)/man$${m##*.}/$${m##*/} || exit 1; \
	done
