// SPDX-License-Identifier: MIT
// R5 test program: lists the translators BTranslatorRoster::Default() has
// and identifies each file given, as Backgrounds' image filter does.
//   identify file...		(build with gcc2 on R5: g++ -o identify identify.cpp -lbe -ltranslation)
#include <TranslatorRoster.h>
#include <Entry.h>
#include <File.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int
main(int argc, char** argv)
{
	BTranslatorRoster* roster = BTranslatorRoster::Default();
	translator_id* list = NULL;
	int32 count = 0;
	if (roster == NULL) {
		printf("no roster\n");
		return 1;
	}
	status_t status = roster->GetAllTranslators(&list, &count);
	printf("translators: %ld (%s)\n", count, strerror(status));
	for (int32 i = 0; i < count; i++) {
		const char* name;
		const char* info;
		int32 version;
		roster->GetTranslatorInfo(list[i], &name, &info, &version);
		printf("  %ld %s\n", list[i], name);
	}
	delete[] list;
	for (int i = 1; i < argc; i++) {
		/* by entry_ref, as a file panel's filter gets it */
		entry_ref ref;
		get_ref_for_path(argv[i], &ref);
		printf("ref: dev %ld dir %Ld name %s\n", ref.device, ref.directory,
			ref.name);
		BFile file(&ref, B_READ_ONLY);
		translator_info info;
		status = file.InitCheck();
		if (status == B_OK)
			/* as Backgrounds' ImageFilter: with the MIME type as hint */
			status = roster->Identify(&file, NULL, &info, 0,
				getenv("HINT"), 0);
		if (status == B_OK)
			printf("%s: %s (%s)\n", argv[i], info.name, info.MIME);
		else
			printf("%s: %s (0x%lx)\n", argv[i], strerror(status), status);
	}
	return 0;
}
