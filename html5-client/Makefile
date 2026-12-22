include ../make.config

.PHONY: all

# BE CAREFUL! Check the 'rm -rf' if you edit this!
OUT = output

all: clean createdirs version coreconfig concat copydeps copyhtml copycss

createdirs: clean
	mkdir ${OUT}
	mkdir ${OUT}/js
	mkdir ${OUT}/css
	mkdir ${OUT}/webfonts

CONCAT = ${OUT}/js/jittertrap-concat.js
concat: createdirs coreconfig version
	cat src/js/jittertrap-welcome.js                   > ${CONCAT}
	cat src/js/jittertrap-coreconfig.js                >> ${CONCAT}
	cat src/js/jittertrap-core.js                      >> ${CONCAT}
	cat src/js/jittertrap-measure.js                   >> ${CONCAT}
	cat src/js/jittertrap-websocket.js                 >> ${CONCAT}
	cat src/js/jittertrap-charting.js                  >> ${CONCAT}
	cat src/js/jittertrap-chart-tput.js               >> ${CONCAT}
	cat src/js/jittertrap-chart-pgaps.js               >> ${CONCAT}
	cat src/js/jittertrap-chart-toptalk.js             >> ${CONCAT}
	cat src/js/jittertrap-chart-rtt.js                 >> ${CONCAT}
	cat src/js/jittertrap-chart-window.js              >> ${CONCAT}
	cat src/js/jittertrap-traps.js                     >> ${CONCAT}
	cat src/js/jittertrap-pcap.js                      >> ${CONCAT}
	cat src/js/jittertrap-mcast.js                     >> ${CONCAT}
	cat src/js/jittertrap-webrtc.js                    >> ${CONCAT}
	cat src/js/jittertrap-programs.js                  >> ${CONCAT}
	cat src/js/jittertrap-version.js                   >> ${CONCAT}
	cat src/js/jittertrap.js                           >> ${CONCAT}

copydeps: createdirs
	cp deps/js/jquery-3.7.1.min.js ${OUT}/js/
	cp deps/js/cbuffer.js ${OUT}/js/
	cp deps/js/bootstrap.bundle.min.js ${OUT}/js/
	cp deps/js/mustache.min.js ${OUT}/js/
	cp deps/js/d3.v7.min.js ${OUT}/js/
	cp deps/js/pako.min.js ${OUT}/js/
	cp deps/css/bootstrap.min.css ${OUT}/css/
	cp deps/css/fontawesome.css ${OUT}/css/
	cp deps/fonts/fa* ${OUT}/webfonts/

copyhtml: createdirs assemble-html
	cp -r src/html/templates ${OUT}/

copycss: createdirs
	cp src/css/jittertrap.css ${OUT}/css/

clean:
	rm -rf ${OUT} || true

GIT_REPO = $(shell ../scripts/git_remote_url.sh)
GIT_BRANCH = $(shell git symbolic-ref --short -q HEAD || true)
GIT_COMMIT = $(shell git rev-parse --short=12 HEAD || true)
GIT_COMMIT_TS = $(shell git show -s --format=%ct HEAD || true)
GIT_ISCLEAN = $(shell ../scripts/git_clean_test.sh)
MAINTAINER_VERSION = $(shell cat ../VERSION)

version:
	cp src/js/jittertrap-version-template.js src/js/jittertrap-version.js
	sed -i 's/##GIT-REPO##/${GIT_REPO}/g' src/js/jittertrap-version.js
	sed -i 's%##GIT-BRANCH##%${GIT_BRANCH}%g' src/js/jittertrap-version.js
	sed -i 's/##GIT-COMMIT##/${GIT_COMMIT}/g' src/js/jittertrap-version.js
	sed -i 's/##GIT-COMMIT-TS##/${GIT_COMMIT_TS}/g' src/js/jittertrap-version.js
	sed -i 's/##GIT-CLEAN##/${GIT_ISCLEAN}/g' src/js/jittertrap-version.js
	sed -i 's/##MAINTAINER-VERSION##/${MAINTAINER_VERSION}/g' src/js/jittertrap-version.js

coreconfig: version
	cp src/js/jittertrap-coreconfig-template.js src/js/jittertrap-coreconfig.js
	sed -i 's/##CORECONFIG-SAMPLEPERIOD##/${SAMPLE_PERIOD_US}/g' src/js/jittertrap-coreconfig.js


IMPAIRMENTS_PART = src/html/panel-impairments.part.html
ifdef DISABLE_IMPAIRMENTS
ifeq ($(DISABLE_IMPAIRMENTS), 1)
IMPAIRMENTS_PART = src/html/panel-impairments-disabled.part.html
endif
endif

PCAP_BUTTON_PART = src/html/pcap-button.part.html
PCAP_DISABLED_MODAL_PART = src/html/empty.part.html
ifdef DISABLE_PCAP
ifeq ($(DISABLE_PCAP), 1)
PCAP_BUTTON_PART = src/html/pcap-button-disabled.part.html
PCAP_DISABLED_MODAL_PART = src/html/pcap-disabled-modal.part.html
endif
endif

TPL = ${OUT}/index.html
assemble-html: createdirs
	cp src/html/favicon.svg ${OUT}
	cp src/html/index.tpl.html ${TPL}
	perl -pe 's|##MODAL-ERROR##|`cat src/html/modal-error.part.html`|ge' -i ${TPL}
	perl -pe 's|##MODAL-ABOUT##|`cat src/html/modal-about.part.html`|ge' -i ${TPL}
	perl -pe 's|##MODAL-HELP##|`cat src/html/modal-help.part.html`|ge' -i ${TPL}
	perl -pe 's|##PANEL-CHARTPARAMS##|`cat src/html/panel-chartparams.part.html`|ge' -i ${TPL}
	perl -pe 's|##PANEL-IMPAIRMENTS##|`cat $(IMPAIRMENTS_PART)`|ge' -i ${TPL}
	perl -pe 's|##PANEL-TRAPS##|`cat src/html/panel-traps.part.html`|ge' -i ${TPL}
	perl -pe 's|##PANEL-MCAST##|`cat src/html/panel-mcast.part.html`|ge' -i ${TPL}
	perl -pe 's|##PCAP-BUTTON##|`cat $(PCAP_BUTTON_PART)`|ge' -i ${TPL}
	perl -pe 's|##PCAP-DISABLED-MODAL##|`cat $(PCAP_DISABLED_MODAL_PART)`|ge' -i ${TPL}
	perl -pe 's|##PRODUCT-BRANDING##|${PRODUCT_BRANDING}|ge' -i ${TPL}
	perl -pe 's|##JQUERY-JS##|$(JQUERY_JS)|g' -i ${TPL}
	perl -pe 's|##MUSTACHE-JS##|$(MUSTACHE_JS)|g' -i ${TPL}
	perl -pe 's|##CBUFFER-JS##|$(CBUFFER_JS)|g' -i ${TPL}
	perl -pe 's|##BOOTSTRAP-JS##|$(BOOTSTRAP_JS)|g' -i ${TPL}
	perl -pe 's|##D3-JS##|$(D3_JS)|g' -i ${TPL}
	perl -pe 's|##PAKO-JS##|$(PAKO_JS)|g' -i ${TPL}

WEB_ROOT = $(abspath ${DESTDIR}$(WEB_SERVER_DOCUMENT_ROOT))
.PHONY: check-install
check-install:
	@test -f ${OUT}/index.html || { echo "make install: run make first"; exit 1; }

# Explicit modes, so the service user can read the files whatever the umask
# (umask 022 covers parent directories that install -d creates).
install: check-install
	umask 022 && cd ${OUT} && find . -type d | while read -r d; do \
		install -d -m 0755 "${WEB_ROOT}/$$d" || exit 1; done
	cd ${OUT} && find . -type f | while read -r f; do \
		install -m 0644 "$$f" "${WEB_ROOT}/$$f" || exit 1; done

.PHONY: test
# Unit tests for the client's pure logic, run under node (no npm needed)
.PHONY: test
test: coreconfig
	node --test test/*.test.js
