# Categorization Behavior

This page summarizes the app's categorization model, especially the parts that
are easy to lose inside a large README.

## Destination sorting default

New profiles use **Use existing folder structure**. New-folder suggestions are
off by default. An existing saved sorting-mode choice is preserved, including
**Create category folders**.

## Two categorization modes

### More refined

- Favors the most semantically accurate category and subcategory for the
  specific file.
- Is less constrained by stable top-level families such as `Documents` or
  `Images` when a more topic-specific category fits better.
- Typical outcomes: `Security / PCI DSS`, `Manuals / Camera Guides`,
  `Wildlife / Lions`.

### More consistent

- Favors stable filesystem-oriented top-level buckets across similar files.
- Reuses recent similar results as consistency hints when the evidence is close.
- Typical outcomes: `Documents / PCI DSS`, `Documents / Camera Guides`,
  `Images / Lions`.

## Supported document and image handling

- Supported document files receive document-specific prompt guidance.
- Supported image files receive image-specific prompt guidance.
- In `More consistent`, those prompt paths strongly prefer stable top-level
  families.
- In `More refined`, the prompt guidance is deliberately looser so semantically
  better top-level categories can survive when no whitelist forces them back.

## Whitelists

- Whitelists can constrain top-level categories only, global subcategories, or
  category-specific branching subcategories.
- Smart branching lets each main category have its own allowed subcategories.
- Whitelists apply in both categorization modes.
- Narrow whitelists are easiest for smaller models, but large whitelists are
  reduced before prompting so the model sees a more relevant candidate set.
- Allowed labels take precedence over learned examples and label-style defaults.
  Their spelling and language are preserved as canonical identities.
- If no permitted pair fits, the file remains unassigned for review. An invalid
  answer is never replaced with the first allowed category or subcategory.
  Abstention is offered only for a nonempty active whitelist. With unrestricted
  category generation, the prompt asks for descriptive labels instead.
- A valid image-category choice is preserved even when `Images` is also allowed.
- The optional unconstrained consistency pass preserves active whitelist
  assignments rather than rewriting them.

## Category language behavior

- Freely generated category labels are chosen canonically in English first;
  explicit whitelist labels retain the user's language and spelling.
- The UI then shows category labels in the selected category language.
- Suggested filenames for supported rename flows are in the category language
  too; see [Filename language](#filename-language).
- Translation preserves proper names, acronyms and identifiers and does not
  change the category's meaning or level of detail.
- With **Use existing folder structure** and new folders allowed, a non-English
  category language asks the model to name new folder segments in that language.
  Existing folders keep their names, and English prompts are unchanged.
- A saved suggestion for a folder that does not exist yet is reused only in the
  language that named it. Suggestions saved before languages were recorded count
  as English, including ones typed by hand. A target typed in the review dialog
  from now on is reused in every language. Routes to folders on disk are always
  reused.
- If the model fails, is stopped or finds no folder, a suggestion in another
  language is used as it is and replaced on a later run. A file with a saved
  category but no usable suggestion keeps the category and is listed without a
  target folder.

## Suggested filenames

Document and image names use concise descriptive words, with the selected word
limit and filename extension preserved. Names are not restricted to nouns only.
Completion requests follow the response format of their task; filename
translation requests plain text, while document analysis requests JSON. A legacy
JSON filename wrapper is unwrapped without adding its keys to the filename.

### Filename language

- Document analysis and API vision connections ask the model for the filename
  directly in a non-English category language. Only the model's filename field
  counts as written in that language; the language of a reply is not detected.
- Local picture models, audio/video tags and fallback names are named in English
  first and then translated. A reply that is only a reserved Windows device name,
  such as `con` or `nul`, is not used as a direct filename.
- The language of a saved name is recorded with it. Names in the current language
  and names typed during review are not translated. A name recorded in another
  language, or saved without a record (as by earlier versions, typed names
  included), is translated into a non-English category language. A failed
  translation is tried again on a later run.
- A translation shown in the review is saved with its language, also for
  rename-only files without a category.
- Switching to English keeps saved names; only a name known to be in another
  language is translated back.
- Category names stay English-canonical and descriptions are unchanged. With
  English as the category language, naming requests are unchanged.

## Document evidence and context budgets

Document analysis extracts up to 8,000 bytes of useful UTF-8 text by default.
Office XML is streamed past style definitions before applying that text limit;
raw XML scanning is separately bounded at 64 MiB. Text is kept on UTF-8 boundaries.

A PDF without embedded text is treated as a scan when the visual model is a
vision-capable API connection and the build includes PDFium. Its first 3 pages are
rendered in grayscale at 2048 pixels on the longest side and transcribed one
request at a time, stopping once the text limit is reached. If a later page fails,
the text already read is used. Without that connection the document reports
`No extractable text`.

These pages are sent whenever such a connection is selected as the visual model,
even while picture analysis is turned off.

When a scan is tried again depends on why it failed:

- **No extractable text**: the scan was never read, or a temporary error occurred
  while reading the pages or summarizing their text (network, timeout, or HTTP 402,
  404, 408, 429 or 5xx). It is tried again on every run that has a vision-capable
  API connection.
- **Page refused or no readable text**: the server rejected the request (any other
  HTTP 4xx), the reply was used up by thinking or empty, or the pages had no
  readable text. It is tried again only after the visual model's URL, model, API
  key, level for reading content (**Thinking level**, or **Thinking: read
  content** while that is **Custom**) or **Thinking budget** changes.
  Changes made only on the server are not noticed; clear the categorization cache
  to try again.
- **Text model refused the pages' text**: the text model rejected the request (any
  other HTTP 4xx), or its reply was used up by thinking or empty. The pages are sent
  again only after the text model or its URL, API key, level for reading content
  or **Thinking budget** changes.
- **Pages cannot be rendered**: it is not tried again until the file or the text
  analysis settings change.

A failed scan is listed under its own name, which does not count as renamed. If
you saved both a category and a name for it, it is not tried again. A saved category
is replaced only if the app guessed it from the filename after the scan failed and
the review was not saved since; otherwise only a new name is suggested. This also
holds after the text model changes and for files waiting for a new folder. Categories
saved by versions that did not mark such guesses are kept as well. Rename-only
mode never changes the category of a scan.

Stopping while a scan is being read leaves that scan as it was. Files that
were finished earlier in the run are still categorized.

When a file's content is analyzed again, its saved category stays in place until a
new one is stored. If categorization fails or is stopped, the old category is kept
and the next run tries again. Runs that suggest only names, or no names, keep the
saved category or name.

Local models count the complete chat prompt with their native tokenizer and
reserve response tokens. Document requests can grow from the configured context
through 4,096 and 8,192 tokens, bounded by model metadata and successful context
allocation. Smaller batch buffers are tried before reducing context. These
document sizes do not change the context configured for later categorization.

If the bounded text still does not fit, the same document analyzer summarizes
token-fitted chunks and combines their summaries. Providers without local token
metadata can split after explicit input-limit errors. Cancellation and request
counts are bounded; when model summarization cannot produce usable output,
bounded extracted text remains available as evidence instead of using only the
filename. Other runtime/API errors retain the existing retry behavior.

Production and native document experiments use this same analyzer and client
budget policy. `AI_FILE_SORTER_DOCUMENT_MAX_CONTEXT_TOKENS` can lower the document
ceiling for experiments or constrained hardware; `AI_FILE_SORTER_CTX_TOKENS`
continues to set the ordinary context. The document-evidence cache version is
updated so old extraction failures are retried with the new reader.

## Cache and learned behavior

- The categorization cache stores past results, rename suggestions, and
  consistency-oriented state so reruns are faster and steadier.
- Learned behavior is separate from the normal cache and comes from review
  decisions that the user explicitly approved.
- The cache acts as local memory for consistency. It does not train or modify
  the underlying model.
- Whitelist caches are checked against the current constraints and selection
  policy. Older results and results from a different whitelist are reanalyzed;
  user-approved learning data is retained. Unassigned results are not cached as
  successful categorizations.
- Missing content evidence does not discard an existing category or destination.
  The app refreshes that evidence first and recategorizes only after successful
  content analysis. Failed decoding or text extraction is remembered for the
  unchanged source and analyzer settings; temporary runtime/API errors remain
  retryable. Changed files, changed analyzer settings, or clearing the
  categorization cache allow another content-analysis attempt.

## Practical reading of the modes

- Use `More refined` when you want the folder structure to follow subject matter
  closely.
- Use `More consistent` when you want the broad folder layout to remain steady
  across mixed batches and repeated runs.
