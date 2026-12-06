# Getting rid of the "Windows protected your PC" warning

Windows SmartScreen shows that warning for any program that is **not code-signed** and has no download reputation
yet. It is not a virus detection. Users can continue with **More info → Run anyway**, but for a public release you
want it gone. There are three routes:

## 1. Microsoft Store (recommended, free)

Publishing through the Microsoft Store removes the warning completely: the Store signs the package itself, and
registration is free for individual developers.

1. Create a developer account at <https://storedeveloper.microsoft.com> (choose *Individual developer*).
2. In Partner Center reserve the name (e.g. *PixelTrunk Pro*) and open **Product identity**: note
   `Package/Identity/Name` and `Package/Identity/Publisher`.
3. On a Windows PC with the Windows SDK installed, open the `store` folder inside the unzipped PixelTrunk folder and run:

   ```powershell
   .\build_msix.ps1 -AppFolder .. -Name "<Identity Name>" -Publisher "<Publisher CN=...>"
   ```

4. Upload `PixelTrunk.msix` under *Packages* in your submission, fill in the listing and submit.

Free and Pro are separate Store products (or Pro as an in-app purchase later).

## 2. Sign the zip release yourself

A signed program shows your name instead of "Unknown publisher". New certificates still build SmartScreen reputation
over the first downloads, but the warning is much milder than for unsigned programs.

* **Azure Artifact Signing** (formerly Trusted Signing), about USD 10 a month. For individuals it is currently only
  available in the USA and Canada; organisations can use it in the USA, Canada, the EU and the UK.
* **A classic OV code-signing certificate** from a CA such as Sectigo, SSL.com, Certum or DigiCert (available in India).
  The certificate is delivered on a hardware token or a cloud HSM.

With a `.pfx` (or after exporting from the vendor's tooling) sign from Linux with:

```bash
scripts/sign_windows.sh out/stage-pro/PixelTrunk cert.pfx 'password'
```

or on Windows with `signtool sign /fd sha256 /tr http://timestamp.digicert.com /td sha256 /a PixelTrunk.exe`.

## 3. Leave it unsigned (testing only)

Fine for friends and testers: *More info → Run anyway*. Not recommended for public downloads.
