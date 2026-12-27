/*
 * libhakios.coolfix.dylib: skip loading SiriTTSSpeechBundle inside CoolMarket.
 *
 * CoolMarket's SMS CAPTCHA WKWebView calls window.speechSynthesis.getVoices(),
 * which triggers TextToSpeech to load SiriTTSSpeechBundle.speechbundle; inside
 * CoolMarket, dyld4::fixupPage64 faults with SIGBUS (ESR=0x9200004f) writing to
 * SiriTTSSpeechBundle.__DATA_CONST. Returning NO from -[NSBundle load...] for
 * that bundle lets TextToSpeech skip it cleanly while keeping MauiTTSSpeechBundle
 * voices available.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <string.h>

static BOOL (*orig_load_err)(id, SEL, id *);
static BOOL (*orig_load)(id, SEL);

static int is_siri_tts_bundle(id bundle)
{
	if (bundle == nil) {
		return 0;
	}
	SEL path_sel = sel_registerName("bundlePath");
	if (!class_respondsToSelector(object_getClass(bundle), path_sel)) {
		return 0;
	}
	id path = ((id (*)(id, SEL))objc_msgSend)(bundle, path_sel);
	if (path == nil) {
		return 0;
	}
	SEL utf8_sel = sel_registerName("UTF8String");
	if (!class_respondsToSelector(object_getClass(path), utf8_sel)) {
		return 0;
	}
	const char *p = ((const char *(*)(id, SEL))objc_msgSend)(path, utf8_sel);
	return p != NULL && strstr(p, "SiriTTSSpeechBundle") != NULL;
}

static BOOL coolfix_load_err(id self, SEL _cmd, id *error)
{
	if (is_siri_tts_bundle(self)) {
		if (error != NULL) {
			*error = nil;
		}
		return NO;
	}
	return orig_load_err != NULL ? orig_load_err(self, _cmd, error) : NO;
}

static BOOL coolfix_load(id self, SEL _cmd)
{
	if (is_siri_tts_bundle(self)) {
		return NO;
	}
	return orig_load != NULL ? orig_load(self, _cmd) : NO;
}

__attribute__((constructor))
static void hakios_coolfix_init(void)
{
	Class cls = objc_getClass("NSBundle");
	if (cls == Nil) {
		return;
	}
	Method m_err = class_getInstanceMethod(cls, sel_registerName("loadAndReturnError:"));
	if (m_err != NULL) {
		orig_load_err = (BOOL (*)(id, SEL, id *))method_setImplementation(m_err, (IMP)coolfix_load_err);
	}
	Method m_load = class_getInstanceMethod(cls, sel_registerName("load"));
	if (m_load != NULL) {
		orig_load = (BOOL (*)(id, SEL))method_setImplementation(m_load, (IMP)coolfix_load);
	}
}
