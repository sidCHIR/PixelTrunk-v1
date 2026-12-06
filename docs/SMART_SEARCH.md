# Smart search (Pro)

*Ctrl+K → type `/smart`* or `Ctrl+Shift+K`, or *right-click → Find Similar (Smart Search)*.

Type what you're looking for ("blue potion bottle with a cork", "stone wall tile", "skeleton archer"), or drop /
pick a reference image, and PixelTrunk ranks the library by how well each asset matches. Double-click a result to
show it in the library, or drag results straight into an engine or a folder.

## How it works

* The model is OpenAI's **CLIP ViT-B/32** (MIT licence) in the ONNX export published as
  `Xenova/clip-vit-base-patch32`, int8-quantised for fast CPU use. It turns pictures and short texts into vectors in
  the same space, so "closest vector" means "best match".
* It runs on this PC through **ONNX Runtime** (MIT, shipped with Pro as `onnxruntime.dll`). Nothing is uploaded.
* The model is an **optional one-time download** (about 150 MB) from Hugging Face, started from the Smart Search
  window. No internet on that PC? Download these two files elsewhere and use **Use Model Files…**:
  * `https://huggingface.co/Xenova/clip-vit-base-patch32/resolve/main/onnx/vision_model_quantized.onnx`
  * `https://huggingface.co/Xenova/clip-vit-base-patch32/resolve/main/onnx/text_model_quantized.onnx`
  They are kept in `%LOCALAPPDATA%\PixelTrunk\models\clip-vit-b32\`.
* Images and 3D models are indexed in the background (audio and fonts are skipped), only new or edited files are
  processed, and the vectors (≈0.5 KB per asset) live in `smart_index\<project>.ptemb`. Pause and resume from the
  Smart Search window.

## Pixel art

CLIP was trained on photos at 224×224. To make it see sprites properly PixelTrunk:

* enlarges small sprites by whole pixels (nearest neighbour) instead of blurring them,
* pads the whole asset into the square instead of cropping its edges,
* puts transparent backgrounds on a plain light grey,
* averages each text query over three phrasings ("…", "a picture of …", "a game sprite of …").

## Checking relevance on your own library

**Check Relevance…** uses your tags as ground truth: every tag with at least 3 indexed assets becomes a search, and
PixelTrunk reports how many of the top 10 results really carry that tag (precision@10), next to what picking at
random would score. Run it after indexing finishes to see how well smart search works on your art before you rely on
it. Descriptive tags (#potion, #skeleton, #wall) give a more meaningful number than technical ones (#32px, #todo).
