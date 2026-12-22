// The home screen's background image (Appearance > Home background), kept in this window's storage rather than in the
// settings file: an image is large, and it belongs to this screen, not to the machine nebula runs on.

const KEY = 'nebula.home.image';

export function homeImage(): string | null {
  try {
    return localStorage.getItem(KEY);
  } catch {
    return null;
  }
}

/** keeps a picked image; false when this window's storage cannot hold it */
export function setHomeImage(dataUrl: string | null): boolean {
  try {
    if (dataUrl) localStorage.setItem(KEY, dataUrl);
    else localStorage.removeItem(KEY);
    return true;
  } catch {
    return false;
  }
}
